/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#include <Python.h>

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include <poll.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/KnobTypes.h"
#include "Engine/LiveSession/SessionClient.h"
#include "Engine/LiveSession/SessionHost.h"
#include "Engine/LiveSession/SessionPersonalViewer.h"
#include "Engine/LiveSession/SessionShared.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/ViewerInstance.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/Session/SessionProtocol.h"

NATRON_NAMESPACE_USING

namespace {

namespace Session = Serialization::Session;

// Background apps all have the Python name app, so each joining user is a child Tests process with
// its own app, driven over its standard input; replies are its "@ " lines.
const char* const kPortEnv = "NATRON_TEST_LIVE_SESSION_PERSONAL_VIEWER_PORT";
const char* const kNameEnv = "NATRON_TEST_LIVE_SESSION_PERSONAL_VIEWER_NAME";
const char* const kPeerSuite = "LiveSessionPersonalViewerPeerProcess";
const int kTimeoutMs = 120000;
const int kStepTimeoutMs = 30000;
// The size a node without a GUI is given in the node graph, which only the GUI and the placement
// code know.
const double kNodeWidth = 80.;
const double kNodeHeight = 30.;

bool
runUntil(const std::function<bool()>& done,
         int timeoutMs = kTimeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }

    return true;
}

void
replyToParent(const std::string& line)
{
    // A leading newline keeps the reply off the end of a line something else printed.
    std::cout << "\n@ " << line << std::endl;
}

NodePtr
createIn(const AppInstancePtr& app,
         const char* pluginID)
{
    CreateNodeArgs args(pluginID, app->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

    return app->createNode(args);
}

std::string
ownerOf(const NodePtr& node)
{
    ViewerInstance* viewer = node ? node->isEffectViewer() : nullptr;

    return viewer ? viewer->getOwner() : std::string();
}

void
setOwner(const NodePtr& viewer,
         const std::string& owner)
{
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(viewer->getKnobByName(kViewerParamOwner));
    ASSERT_NE(knob.get(), nullptr);
    knob->setValue(owner);
}

int
intKnobValue(const NodePtr& node,
             const char* name)
{
    KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

    return knob ? knob->getValue() : -1000;
}

bool
isTopLevelViewer(const AppInstancePtr& app,
                 const NodePtr& node)
{
    return node && node->isActivated() && node->isEffectViewer() && (node->getGroup() == app->getProject());
}

// The script names of the project's top-level viewers, in project order.
std::string
viewerNames(const AppInstancePtr& app)
{
    std::ostringstream out;
    out << "viewers";
    const NodesList nodes = app->getProject()->getNodes();
    for (const NodePtr& node : nodes) {
        if (isTopLevelViewer(app, node)) {
            out << ' ' << node->getScriptName();
        }
    }

    return out.str();
}

int
viewersOwnedBy(const AppInstancePtr& app,
               const std::string& owner)
{
    int count = 0;
    const NodesList nodes = app->getProject()->getNodes();
    for (const NodePtr& node : nodes) {
        if (isTopLevelViewer(app, node) && (ownerOf(node) == owner)) {
            ++count;
        }
    }

    return count;
}

// Everything a personal viewer is made with, in one line both processes can compare.
std::string
describeViewer(const AppInstancePtr& app,
               const std::string& name)
{
    NodePtr node = app->getProject()->getNodeByName(name);
    if (!isTopLevelViewer(app, node)) {
        return "missing";
    }
    std::ostringstream out;
    const std::string owner = ownerOf(node);
    out << "viewer owner=" << (owner.empty() ? "-" : owner);
    for (int i = 0; i < node->getNInputs(); ++i) {
        if (NodePtr input = node->getRealInput(i)) {
            out << " in" << i << '=' << input->getScriptName();
        }
    }
    double x = 0., y = 0.;
    node->getPosition(&x, &y);
    out << " a=" << intKnobValue(node, kViewerParamAInput) << " b=" << intKnobValue(node, kViewerParamBInput) << " at=" << x << ',' << y;

    return out.str();
}

bool
isGone(const AppInstancePtr& app,
       const std::string& name)
{
    NodePtr node = app->getProject()->getNodeByName(name);

    return !node || !node->isActivated();
}

std::string
joinAs(const AppInstancePtr& app,
       quint16 port,
       const QString& name)
{
    QString endReason;
    QMetaObject::Connection ended = QObject::connect(app.get(), &AppInstance::liveSessionEnded, [&endReason](const QString& reason) { endReason = reason; });
    app->joinLiveSession(QString::fromUtf8("127.0.0.1"), port, name);
    const bool joined = runUntil([&app]() { return app->getLiveSessionState() != AppInstance::LiveSessionState::eConnecting; })
        && (app->getLiveSessionState() == AppInstance::LiveSessionState::eJoined);
    QObject::disconnect(ended);
    if (!joined) {
        return "left " + endReason.toStdString();
    }
    // The personal viewer is made from a queued call once the join has been applied.
    if (!runUntil([&app]() { return app->getLiveSessionPersonalViewer() != nullptr; }, kStepTimeoutMs)) {
        return "no viewer";
    }
    app->getLiveSessionClient()->flushLocalEdits();

    return "joined " + app->getLiveSessionPersonalViewer()->getScriptName();
}

// Replaces this user's personal viewer with one called name, made at "<x> <y>" as one recorded
// creation and sent on its own. A following "move <x> <y>", or "colour", is sent as a second edit,
// so the host has not acknowledged the creation when it is made.
std::string
remakePersonalViewer(const AppInstancePtr& app,
                     const QString& displayName,
                     const std::string& name,
                     std::istream& in)
{
    double x = 0., y = 0.;
    in >> x >> y;
    SessionClient* client = app->getLiveSessionClient();
    if (in.fail() || !client) {
        return "bad";
    }
    std::string then;
    double thenX = 0., thenY = 0.;
    in >> then;
    if (then == "move") {
        in >> thenX >> thenY;
        if (in.fail()) {
            return "bad";
        }
    } else if (!then.empty() && (then != "colour")) {
        return "bad";
    }
    LiveSession::removePersonalViewer(app, displayName);
    NodePtr viewer;
    {
        GraphEditRecorder::CreationScope creation(app.get());
        CreateNodeArgs args(PLUGINID_NATRON_VIEWER, app->getProject());
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        viewer = app->createNode(args);
        if (viewer) {
            viewer->setPosition(x, y);
            setOwner(viewer, displayName.toStdString());
        }
    }
    if (!viewer) {
        return "failed";
    }
    client->flushLocalEdits();
    if (then == "move") {
        viewer->setPosition(thenX, thenY);
    } else if (then == "colour") {
        viewer->setColor(0.2, 0.6, 0.3);
    }
    client->flushLocalEdits();

    return "made " + viewer->getScriptName();
}

std::string
peerCommand(const AppInstancePtr& app,
            quint16 port,
            const QString& displayName,
            const std::string& line,
            bool* quit)
{
    std::istringstream in(line);
    std::string verb;
    in >> verb;
    if (verb == "quit") {
        *quit = true;

        return "bye";
    }
    if (verb == "join") {
        return joinAs(app, port, displayName);
    }
    if (verb == "leave") {
        app->leaveLiveSession();
        const bool left = runUntil([&app]() { return app->getLiveSessionState() == AppInstance::LiveSessionState::eNone; }, kStepTimeoutMs);

        return left ? "left" : "timeout";
    }
    if (verb == "viewers") {
        return viewerNames(app);
    }
    if (verb == "personal") {
        NodePtr viewer = app->getLiveSessionPersonalViewer();

        return viewer ? viewer->getScriptName() : std::string("none");
    }
    if (verb == "state") {
        SessionClient* client = app->getLiveSessionClient();
        std::ostringstream out;
        if (!client) {
            out << "state 0 0 0 0";
        } else {
            client->flushLocalEdits();
            out << "state " << client->seq() << ' ' << int(client->hasPending()) << ' ' << int(client->isIdle()) << ' '
                << int(client->state() == SessionClient::State::eJoined);
        }

        return out.str();
    }
    if (verb == "yaml") {
        std::string path;
        std::getline(in >> std::ws, path);
        QFile file(QString::fromStdString(path));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return "failed";
        }
        const std::string yaml = LiveSession::canonicalProjectYaml(app->getProject());
        const bool written = file.write(yaml.data(), static_cast<qint64>(yaml.size())) == static_cast<qint64>(yaml.size());

        return written ? "ok" : "failed";
    }
    std::string name;
    in >> name;
    if (verb == "viewer") {
        return describeViewer(app, name);
    }
    if (verb == "waitgone") {
        return runUntil([&app, &name]() { return isGone(app, name); }, kStepTimeoutMs) ? "gone" : "timeout";
    }
    if (verb == "remake") {
        return remakePersonalViewer(app, displayName, name, in);
    }

    return "unknown";
}

struct PeerState {
    bool ok = false;
    std::uint64_t seq = 0;
    bool pending = false;
    bool idle = false;
    bool joined = false;
};

// A joining user in a child Tests process.
class Peer {
public:
    Peer(quint16 port,
         const char* name)
    {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromUtf8(kPortEnv), QString::number(port));
        environment.insert(QString::fromUtf8(kNameEnv), QString::fromUtf8(name));
        _process.setProcessEnvironment(environment);
        _process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        _process.start(QCoreApplication::applicationFilePath(),
                       QStringList() << QString::fromUtf8("--gtest_filter=%1.*").arg(QString::fromUtf8(kPeerSuite)));
        _started = _process.waitForStarted(30000);
    }

    ~Peer()
    {
        if (_process.state() != QProcess::NotRunning) {
            _process.kill();
            _process.waitForFinished(30000);
        }
    }

    bool started() const
    {
        return _started;
    }

    // The next reply, or "dead" or "timeout". This process's events run meanwhile, so the host
    // keeps serving the session.
    std::string reply()
    {
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            while (_process.canReadLine()) {
                const std::string line = QString::fromUtf8(_process.readLine()).trimmed().toStdString();
                if (line.compare(0, 2, "@ ") == 0) {
                    return line.substr(2);
                }
                if (!line.empty()) {
                    _output += line + "\n";
                    if (_output.size() > 16384) {
                        _output.erase(0, _output.size() - 16384);
                    }
                }
            }
            if (_process.state() == QProcess::NotRunning) {
                return "dead";
            }
            if (timer.elapsed() > kTimeoutMs) {
                return "timeout";
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
    }

    std::string command(const std::string& line)
    {
        const std::string withEnd = line + "\n";
        _process.write(withEnd.data(), static_cast<qint64>(withEnd.size()));
        _process.waitForBytesWritten(30000);

        return reply();
    }

    PeerState state()
    {
        PeerState state;
        std::istringstream in(command("state"));
        std::string word;
        int pending = 0;
        int idle = 0;
        int joined = 0;
        in >> word >> state.seq >> pending >> idle >> joined;
        state.ok = (word == "state") && !in.fail();
        state.pending = pending != 0;
        state.idle = idle != 0;
        state.joined = joined != 0;

        return state;
    }

    // Ends the process without a goodbye, as a crash or a lost machine would.
    void kill()
    {
        _process.kill();
        _process.waitForFinished(30000);
        _killed = true;
    }

    // True when the child ended cleanly, its own expectations included, or was killed.
    bool finish()
    {
        if (_killed) {
            return true;
        }
        if (_process.state() != QProcess::NotRunning) {
            (void)command("quit");
            _process.closeWriteChannel();
        }
        if (!_process.waitForFinished(60000)) {
            _process.kill();
            _process.waitForFinished(30000);

            return false;
        }

        return (_process.exitStatus() == QProcess::NormalExit) && (_process.exitCode() == 0);
    }

    const std::string& output() const
    {
        return _output;
    }

private:
    QProcess _process;
    bool _started = false;
    bool _killed = false;
    std::string _output;
};

// A connection speaking the protocol directly, to see what the host answers a hello.
class RawClient {
public:
    RawClient()
    {
        _readyRead = QObject::connect(&_socket, &QTcpSocket::readyRead, [this]() { read(); });
        _closed = QObject::connect(&_socket, &QTcpSocket::disconnected, [this]() {
            read();
            _disconnected = true;
        });
    }

    ~RawClient()
    {
        QObject::disconnect(_readyRead);
        QObject::disconnect(_closed);
        _socket.abort();
    }

    RawClient(const RawClient&) = delete;
    RawClient& operator=(const RawClient&) = delete;

    // Sends a hello as name and waits for the welcome or the end of the connection.
    bool join(quint16 port,
              const std::string& name)
    {
        _socket.connectToHost(QString::fromUtf8("127.0.0.1"), port);
        if (!runUntil([this]() { return _socket.state() == QAbstractSocket::ConnectedState; }, kStepTimeoutMs)) {
            return false;
        }
        Session::HelloMessage hello;
        hello.name = name;
        hello.natronVersion = NATRON_VERSION_STRING;
        const std::vector<std::byte> frame = Session::frameSessionMessage(hello);
        _socket.write(reinterpret_cast<const char*>(frame.data()), static_cast<qint64>(frame.size()));
        _socket.flush();
        runUntil([this]() { return (welcome() != nullptr) || _disconnected; }, kStepTimeoutMs);

        return welcome() != nullptr;
    }

    bool disconnected() const
    {
        return _disconnected;
    }

    const Session::WelcomeMessage* welcome() const
    {
        for (const Session::SessionMessage& message : _messages) {
            if (const Session::WelcomeMessage* found = std::get_if<Session::WelcomeMessage>(&message)) {
                return found;
            }
        }

        return nullptr;
    }

    void send(const Session::SessionMessage& message)
    {
        const std::vector<std::byte> frame = Session::frameSessionMessage(message);
        _socket.write(reinterpret_cast<const char*>(frame.data()), static_cast<qint64>(frame.size()));
        _socket.flush();
    }

    // Where the host's broadcasts last put the creation of nodeId, as "x,y", or empty before any
    // creation of it arrived. fromSelf reads only this client's acknowledged edits.
    std::string createdAt(const std::string& nodeId,
                          bool fromSelf) const
    {
        const Session::WelcomeMessage* welcomed = welcome();
        std::string at;
        for (const Session::SessionMessage& message : _messages) {
            const Session::BroadcastMessage* broadcast = std::get_if<Session::BroadcastMessage>(&message);
            if (!broadcast || !welcomed || ((broadcast->originUser == welcomed->userId) != fromSelf)) {
                continue;
            }
            for (const Serialization::GraphOp& op : broadcast->ops) {
                const Serialization::CreateNodeOp* create = std::get_if<Serialization::CreateNodeOp>(&op);
                if (create && create->node && (create->node->id == nodeId) && create->node->layout.hasPosition) {
                    std::ostringstream out;
                    out << create->node->layout.x << ',' << create->node->layout.y;
                    at = out.str();
                }
            }
        }

        return at;
    }

    std::string byeReason() const
    {
        for (const Session::SessionMessage& message : _messages) {
            if (const Session::ByeMessage* bye = std::get_if<Session::ByeMessage>(&message)) {
                return bye->reason;
            }
        }

        return std::string();
    }

private:
    void read()
    {
        const QByteArray bytes = _socket.readAll();
        _decoder.feed(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        Session::SessionMessage message;
        while (_decoder.next(&message) == Session::SessionFrameDecoder::Status::eMessage) {
            _messages.push_back(message);
        }
    }

    QTcpSocket _socket;
    QMetaObject::Connection _readyRead;
    QMetaObject::Connection _closed;
    Session::SessionFrameDecoder _decoder;
    std::vector<Session::SessionMessage> _messages;
    bool _disconnected = false;
};

RectD
graphRect(const NodePtr& node)
{
    double x = 0., y = 0., w = 0., h = 0.;
    node->getPosition(&x, &y);
    node->getSize(&w, &h);

    return RectD(x, y, x + ((w > 0.) ? w : kNodeWidth), y + ((h > 0.) ? h : kNodeHeight));
}

std::string
positionOf(const NodePtr& node)
{
    double x = 0., y = 0.;
    node->getPosition(&x, &y);
    std::ostringstream out;
    out << x << ',' << y;

    return out.str();
}

} // namespace

// Runs only in a child started by the tests below, as one joining user of their host.
class LiveSessionPersonalViewerPeerProcess
    : public BaseTest {
};

TEST_F(LiveSessionPersonalViewerPeerProcess, ServesTheTestThatStartedIt)
{
    const char* portText = std::getenv(kPortEnv);
    if (!portText) {
        return;
    }
    const char* nameText = std::getenv(kNameEnv);
    const QString name = QString::fromUtf8(nameText ? nameText : "client");
    const quint16 port = static_cast<quint16>(std::atoi(portText));
    AppInstancePtr app = getApp();
    ASSERT_NE(app, nullptr);

    const std::string joined = joinAs(app, port, name);
    replyToParent(joined);
    if (joined.compare(0, 7, "joined ") != 0) {
        FAIL() << "could not join: " << joined;
    }

    bool quit = false;
    std::string input;
    while (!quit) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        pollfd stdinPoll;
        stdinPoll.fd = STDIN_FILENO;
        stdinPoll.events = POLLIN;
        stdinPoll.revents = 0;
        if ((poll(&stdinPoll, 1, 1) > 0) && (stdinPoll.revents & (POLLIN | POLLHUP))) {
            char buffer[4096];
            const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count <= 0) {
                break;
            }
            input.append(buffer, static_cast<std::size_t>(count));
        }
        std::string::size_type end;
        while (!quit && ((end = input.find('\n')) != std::string::npos)) {
            const std::string line = input.substr(0, end);
            input.erase(0, end + 1);
            replyToParent(peerCommand(app, port, name, line, &quit));
        }
    }
    app->leaveLiveSession();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

class LiveSessionPersonalViewerTest
    : public BaseTest {
protected:
    void SetUp() override
    {
        BaseTest::SetUp();
        _app = getApp();
        ASSERT_NE(_app, nullptr);
        _app->getProject()->reset(false, true);
        ASSERT_TRUE(_dir.isValid());
    }

    void TearDown() override
    {
        for (const std::unique_ptr<Peer>& peer : _peers) {
            EXPECT_TRUE(peer->finish()) << "a client process failed: " << peer->output();
        }
        _peers.clear();
        if (_app) {
            _app->leaveLiveSession();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            _app->getProject()->reset(false, true);
        }
        BaseTest::TearDown();
    }

    // Blur1 shown in Viewer1.
    void buildComp()
    {
        _blur = createIn(_app, PLUGINID_NATRON_BLUR);
        _viewer = createIn(_app, PLUGINID_NATRON_VIEWER);
        ASSERT_NE(_blur.get(), nullptr);
        ASSERT_NE(_viewer.get(), nullptr);
        ASSERT_EQ(_blur->getScriptName(), "Blur1");
        ASSERT_EQ(_viewer->getScriptName(), "Viewer1");
        ASSERT_TRUE(NodeCollection::connectNodes(0, _blur, _viewer, false));
        _viewer->setPosition(100., 200.);
    }

    quint16 host()
    {
        QString error;
        EXPECT_TRUE(_app->hostLiveSession(QString::fromUtf8("127.0.0.1"), 0, QString::fromUtf8("host"), &error)) << error.toStdString();

        return _app->getLiveSessionHost() ? _app->getLiveSessionHost()->serverPort() : 0;
    }

    // Starts a joining user and returns its first reply, "joined <its personal viewer>" on success.
    std::string join(quint16 port,
                     const char* name)
    {
        _peers.push_back(std::make_unique<Peer>(port, name));
        if (!_peers.back()->started()) {
            return "not started";
        }

        return _peers.back()->reply();
    }

    NodePtr hostNode(const std::string& name) const
    {
        return _app->getProject()->getNodeByName(name);
    }

    bool hostHasViewer(const std::string& name,
                       const std::string& owner)
    {
        return runUntil([this, &name, &owner]() {
            NodePtr node = hostNode(name);

            return isTopLevelViewer(_app, node) && (ownerOf(node) == owner);
        },
                        kStepTimeoutMs);
    }

    bool hostLoses(const std::string& name)
    {
        return runUntil([this, &name]() { return isGone(_app, name); }, kStepTimeoutMs);
    }

    // Runs the session until every edit made has reached every joined peer.
    bool quiesce()
    {
        SessionHost* host = _app->getLiveSessionHost();
        if (!host) {
            return false;
        }
        int quietRounds = 0;
        std::uint64_t lastSeq = ~std::uint64_t(0);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < kTimeoutMs) {
            host->flushLocalEdits();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            bool quiet = host->isIdle();
            for (const std::unique_ptr<Peer>& peer : _peers) {
                const PeerState state = peer->state();
                if (!state.ok) {
                    ADD_FAILURE() << "a client stopped answering: " << peer->output();

                    return false;
                }
                quiet = quiet && state.joined && !state.pending && state.idle && (state.seq == host->seq());
            }
            quietRounds = (quiet && (host->seq() == lastSeq)) ? quietRounds + 1 : 0;
            lastSeq = host->seq();
            if (quietRounds >= 5) {
                return true;
            }
        }

        return false;
    }

    std::string peerYaml(Peer& peer)
    {
        const QString path = _dir.filePath(QString::fromUtf8("peer.yaml"));
        if (peer.command("yaml " + path.toStdString()) != "ok") {
            return std::string();
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::string();
        }

        return file.readAll().toStdString();
    }

    AppInstancePtr _app;
    NodePtr _blur;
    NodePtr _viewer;
    std::vector<std::unique_ptr<Peer>> _peers;
    QTemporaryDir _dir;
};

TEST_F(LiveSessionPersonalViewerTest, PositionGoesRightOfTheRightMostViewer)
{
    const std::vector<RectD> viewers = {
        RectD(0., 0., 80., 30.),
        RectD(200., 50., 280., 80.),
        RectD(100., -40., 180., -10.),
    };
    const QPointF position = LiveSession::personalViewerPosition(viewers, RectD(-500., -500., 500., 500.));
    EXPECT_DOUBLE_EQ(position.x(), 200. + 80. + 30.);
    EXPECT_DOUBLE_EQ(position.y(), 50.);
}

TEST_F(LiveSessionPersonalViewerTest, PositionWithoutViewersIsBelowTheGraph)
{
    // Node-graph y points down, so below the graph is past its largest y.
    const QPointF position = LiveSession::personalViewerPosition(std::vector<RectD>(), RectD(10., 20., 300., 400.));
    EXPECT_DOUBLE_EQ(position.x(), 10.);
    EXPECT_DOUBLE_EQ(position.y(), 400. + 30.);

    const QPointF empty = LiveSession::personalViewerPosition(std::vector<RectD>(), RectD());
    EXPECT_DOUBLE_EQ(empty.x(), 0.);
    EXPECT_DOUBLE_EQ(empty.y(), 0.);
}

TEST_F(LiveSessionPersonalViewerTest, TheHostClaimsItsUnownedViewer)
{
    buildComp();
    const std::string before = viewerNames(_app);
    const std::size_t nodeCount = _app->getProject()->getNodes().size();

    ASSERT_NE(host(), 0);
    EXPECT_EQ(ownerOf(_viewer), "host");
    EXPECT_EQ(_app->getLiveSessionPersonalViewer(), _viewer);
    EXPECT_EQ(_app->getProject()->getNodes().size(), nodeCount) << "the host made a viewer though one was free";
    EXPECT_EQ(viewerNames(_app), before);
}

TEST_F(LiveSessionPersonalViewerTest, AJoiningUserGetsAViewerOnEveryPeer)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);

    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    NodePtr mine = hostNode("Viewer_alice");
    ASSERT_NE(mine.get(), nullptr);
    EXPECT_EQ(mine->getRealInput(0), _blur) << "the new viewer is not wired like Viewer1";
    EXPECT_EQ(intKnobValue(mine, kViewerParamAInput), intKnobValue(_viewer, kViewerParamAInput));
    EXPECT_EQ(intKnobValue(mine, kViewerParamBInput), intKnobValue(_viewer, kViewerParamBInput));
    double viewerX = 0., viewerY = 0., mineX = 0., mineY = 0.;
    _viewer->getPosition(&viewerX, &viewerY);
    mine->getPosition(&mineX, &mineY);
    EXPECT_GT(mineX, viewerX) << "the new viewer is not right of Viewer1";
    EXPECT_DOUBLE_EQ(mineY, viewerY);
    EXPECT_EQ(ownerOf(_viewer), "host");

    Peer& alice = *_peers.back();
    EXPECT_EQ(alice.command("viewers"), viewerNames(_app));
    EXPECT_EQ(alice.command("viewer Viewer_alice"), describeViewer(_app, "Viewer_alice"));
    EXPECT_EQ(alice.command("viewer Viewer1"), describeViewer(_app, "Viewer1"));
    EXPECT_EQ(alice.command("personal"), "Viewer_alice");
    EXPECT_EQ(peerYaml(alice), LiveSession::canonicalProjectYaml(_app->getProject()));
}

TEST_F(LiveSessionPersonalViewerTest, LeavingDeletesTheViewerOnEveryPeer)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    ASSERT_EQ(join(port, "bob"), "joined Viewer_bob") << _peers.back()->output();
    Peer& alice = *_peers[0];
    Peer& bob = *_peers[1];
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    ASSERT_TRUE(hostHasViewer("Viewer_bob", "bob"));
    ASSERT_TRUE(runUntil([this]() { return _app->getLiveSessionPeerCount() == 2; }, kStepTimeoutMs));

    ASSERT_EQ(alice.command("leave"), "left");
    EXPECT_TRUE(hostLoses("Viewer_alice")) << "the host kept the viewer of a user who left";
    EXPECT_EQ(bob.command("waitgone Viewer_alice"), "gone") << "a remaining peer kept the viewer of a user who left";
    EXPECT_EQ(viewerNames(_app), "viewers Viewer1 Viewer_bob");
    EXPECT_EQ(ownerOf(_viewer), "host");
    EXPECT_EQ(_viewer->getRealInput(0), _blur);

    EXPECT_TRUE(alice.finish()) << alice.output();
    _peers.erase(_peers.begin());
    ASSERT_TRUE(quiesce()) << "the session did not settle";
    EXPECT_EQ(bob.command("viewers"), viewerNames(_app));
    EXPECT_EQ(bob.command("viewer Viewer1"), describeViewer(_app, "Viewer1"));
}

TEST_F(LiveSessionPersonalViewerTest, ADroppedPeerLosesItsViewer)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    ASSERT_EQ(join(port, "bob"), "joined Viewer_bob") << _peers.back()->output();
    Peer& alice = *_peers[0];
    Peer& bob = *_peers[1];
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    ASSERT_TRUE(hostHasViewer("Viewer_bob", "bob"));
    ASSERT_EQ(bob.command("viewers"), "viewers Viewer1 Viewer_alice Viewer_bob");

    alice.kill();
    EXPECT_TRUE(hostLoses("Viewer_alice")) << "the host kept the viewer of a dropped user";
    EXPECT_EQ(bob.command("waitgone Viewer_alice"), "gone") << "a remaining peer kept the viewer of a dropped user";
    EXPECT_EQ(viewerNames(_app), "viewers Viewer1 Viewer_bob");
    EXPECT_EQ(ownerOf(_viewer), "host");
}

TEST_F(LiveSessionPersonalViewerTest, RejoiningMakesAFreshViewer)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));

    ASSERT_EQ(alice.command("leave"), "left");
    ASSERT_TRUE(hostLoses("Viewer_alice"));
    ASSERT_EQ(alice.command("join"), "joined Viewer_alice") << alice.output();
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    EXPECT_EQ(viewersOwnedBy(_app, "alice"), 1);
    EXPECT_EQ(viewerNames(_app), "viewers Viewer1 Viewer_alice");
    EXPECT_EQ(alice.command("viewers"), viewerNames(_app));
    EXPECT_EQ(alice.command("viewer Viewer_alice"), describeViewer(_app, "Viewer_alice"));
}

TEST_F(LiveSessionPersonalViewerTest, ADuplicateDisplayNameIsRefused)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    const std::string aliceViewer = describeViewer(_app, "Viewer_alice");

    const char* const taken[] = { "alice", " alice ", "host" };
    for (const char* name : taken) {
        RawClient again;
        EXPECT_FALSE(again.join(port, name)) << "'" << name << "' was let in twice";
        EXPECT_TRUE(runUntil([&again]() { return again.disconnected(); }, kStepTimeoutMs)) << name;
        EXPECT_NE(again.byeReason().find("is already in this session"), std::string::npos) << name << ": " << again.byeReason();
    }
    RawClient nameless;
    EXPECT_FALSE(nameless.join(port, "  "));
    EXPECT_TRUE(runUntil([&nameless]() { return nameless.disconnected(); }, kStepTimeoutMs));
    EXPECT_FALSE(nameless.byeReason().empty());

    // A refused join deletes nothing: the round trip lets any queued deletion run first.
    ASSERT_TRUE(quiesce()) << "the session did not settle";
    EXPECT_EQ(_app->getLiveSessionPeerCount(), 1);
    EXPECT_EQ(describeViewer(_app, "Viewer_alice"), aliceViewer);
    EXPECT_EQ(viewerNames(_app), "viewers Viewer1 Viewer_alice");
    EXPECT_EQ(alice.command("viewers"), viewerNames(_app));
}

TEST_F(LiveSessionPersonalViewerTest, TheOwnerSurvivesSaveAndLoad)
{
    buildComp();
    setOwner(_viewer, "alice");
    NodePtr unowned = createIn(_app, PLUGINID_NATRON_VIEWER);
    ASSERT_NE(unowned.get(), nullptr);
    const std::string unownedName = unowned->getScriptName();

    const QString dirPath = _dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("personal-viewer.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(_app->getProject()->saveProject(dirPath, fileName, &savedFilePath));
    _viewer.reset();
    _blur.reset();
    unowned.reset();
    _app->getProject()->reset(false, true);
    ASSERT_EQ(hostNode("Viewer1"), nullptr);

    ASSERT_NE(_app->loadProject((dirPath + fileName).toStdString()), nullptr);
    NodePtr loaded = hostNode("Viewer1");
    ASSERT_NE(loaded.get(), nullptr);
    EXPECT_EQ(ownerOf(loaded), "alice");
    NodePtr loadedUnowned = hostNode(unownedName);
    ASSERT_NE(loadedUnowned.get(), nullptr);
    EXPECT_EQ(ownerOf(loadedUnowned), "");
    EXPECT_EQ(LiveSession::findPersonalViewer(_app->getProject(), QString::fromUtf8("alice")), loaded);
}

TEST_F(LiveSessionPersonalViewerTest, ADuplicateOwnerPicksTheFirst)
{
    buildComp();
    setOwner(_viewer, "alice");
    NodePtr copy = createIn(_app, PLUGINID_NATRON_VIEWER);
    NodePtr spare = createIn(_app, PLUGINID_NATRON_VIEWER);
    ASSERT_NE(copy.get(), nullptr);
    ASSERT_NE(spare.get(), nullptr);
    setOwner(copy, "alice");
    const std::string viewers = viewerNames(_app);

    EXPECT_EQ(LiveSession::findPersonalViewer(_app->getProject(), QString::fromUtf8("alice")), _viewer);
    EXPECT_EQ(LiveSession::ensurePersonalViewer(_app, QString::fromUtf8("alice"), false), _viewer);
    EXPECT_EQ(viewerNames(_app), viewers) << "a viewer was made though alice has one";

    const quint16 port = host();
    ASSERT_NE(port, 0);
    EXPECT_EQ(_app->getLiveSessionPersonalViewer(), spare) << "the host did not claim the unowned viewer";
    ASSERT_EQ(join(port, "alice"), "joined Viewer1") << _peers.back()->output();
    ASSERT_TRUE(quiesce()) << "the session did not settle";
    EXPECT_EQ(viewerNames(_app), viewers);
    EXPECT_EQ(viewersOwnedBy(_app, "alice"), 2);
    EXPECT_EQ(_peers.back()->command("viewers"), viewers);
}

TEST_F(LiveSessionPersonalViewerTest, NearSimultaneousJoinsGetSeparateViewers)
{
    buildComp();

    // What each client sends when its copy of the graph holds only Viewer1: a personal viewer
    // right of Viewer1, made from a stand-in viewer the host then forgets.
    const QPointF stale = LiveSession::personalViewerPosition({ graphRect(_viewer) }, RectD());
    auto staleCreation = [this, &stale](const std::string& owner,
                                        const std::string& nodeId) {
        Serialization::CreateNodeOp create;
        NodePtr standIn = createIn(_app, PLUGINID_NATRON_VIEWER);
        if (!standIn) {
            return create;
        }
        setOwner(standIn, owner);
        standIn->setPosition(stale.x(), stale.y());
        const std::vector<Serialization::GraphOp> ops = LiveSession::nodeStateOps(standIn);
        standIn->destroyNode(true, false);
        const Serialization::CreateNodeOp* made = ops.empty() ? nullptr : std::get_if<Serialization::CreateNodeOp>(&ops.front());
        if (!made || !made->node) {
            return create;
        }
        create.parentId = made->parentId;
        create.node = std::make_shared<Serialization::NodeSerialization>(*made->node);
        create.node->id = nodeId;
        create.node->scriptName = "Viewer_" + owner;
        create.node->label = create.node->scriptName;

        return create;
    };
    const std::string aliceId = "a11ce000000000000000000000000001";
    const std::string bobId = "b0b00000000000000000000000000002";
    const Serialization::CreateNodeOp aliceCreation = staleCreation("alice", aliceId);
    const Serialization::CreateNodeOp bobCreation = staleCreation("bob", bobId);
    ASSERT_NE(aliceCreation.node.get(), nullptr);
    ASSERT_NE(bobCreation.node.get(), nullptr);
    ASSERT_EQ(viewerNames(_app), "viewers Viewer1");

    const quint16 port = host();
    ASSERT_NE(port, 0);
    RawClient alice;
    RawClient bob;
    ASSERT_TRUE(alice.join(port, "alice"));
    ASSERT_TRUE(bob.join(port, "bob"));

    alice.send(Session::OpsMessage { 1, { Serialization::GraphOp(aliceCreation) } });
    bob.send(Session::OpsMessage { 1, { Serialization::GraphOp(bobCreation) } });
    ASSERT_TRUE(hostHasViewer("Viewer_alice", "alice"));
    ASSERT_TRUE(hostHasViewer("Viewer_bob", "bob"));
    ASSERT_TRUE(runUntil([&]() {
        return !alice.createdAt(aliceId, true).empty() && !bob.createdAt(bobId, true).empty()
            && !alice.createdAt(bobId, false).empty() && !bob.createdAt(aliceId, false).empty();
    },
                         kStepTimeoutMs));

    NodePtr aliceViewer = hostNode("Viewer_alice");
    NodePtr bobViewer = hostNode("Viewer_bob");
    ASSERT_NE(aliceViewer.get(), nullptr);
    ASSERT_NE(bobViewer.get(), nullptr);
    EXPECT_NE(positionOf(aliceViewer), positionOf(bobViewer)) << "both personal viewers sit at " << positionOf(aliceViewer);
    EXPECT_FALSE(graphRect(aliceViewer).intersects(graphRect(bobViewer))) << "the personal viewers overlap";
    EXPECT_FALSE(graphRect(aliceViewer).intersects(graphRect(_viewer))) << "Viewer_alice overlaps Viewer1";
    EXPECT_FALSE(graphRect(bobViewer).intersects(graphRect(_viewer))) << "Viewer_bob overlaps Viewer1";
    // The first creation to arrive keeps the spot right of Viewer1, and the second goes right of it.
    const RectD first = graphRect(aliceViewer).x1 < graphRect(bobViewer).x1 ? graphRect(aliceViewer) : graphRect(bobViewer);
    const RectD second = graphRect(aliceViewer).x1 < graphRect(bobViewer).x1 ? graphRect(bobViewer) : graphRect(aliceViewer);
    EXPECT_DOUBLE_EQ(first.x1, stale.x());
    EXPECT_DOUBLE_EQ(first.y1, stale.y());
    EXPECT_GT(second.x1, first.x2);
    EXPECT_DOUBLE_EQ(second.y1, stale.y());

    // Every client, the one that made the viewer included, is told where the host put it.
    EXPECT_EQ(alice.createdAt(aliceId, true), positionOf(aliceViewer));
    EXPECT_EQ(bob.createdAt(aliceId, false), positionOf(aliceViewer));
    EXPECT_EQ(bob.createdAt(bobId, true), positionOf(bobViewer));
    EXPECT_EQ(alice.createdAt(bobId, false), positionOf(bobViewer));
}

TEST_F(LiveSessionPersonalViewerTest, TheCreatorAdoptsWhereTheHostPlacedItsViewer)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    double viewerX = 0., viewerY = 0.;
    _viewer->getPosition(&viewerX, &viewerY);
    std::ostringstream onViewer1;
    onViewer1 << "remake Mine " << viewerX << ' ' << viewerY;
    ASSERT_EQ(alice.command(onViewer1.str()), "made Mine") << alice.output();
    ASSERT_TRUE(hostHasViewer("Mine", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    NodePtr mine = hostNode("Mine");
    ASSERT_NE(mine.get(), nullptr);
    const QPointF placed = LiveSession::personalViewerPosition({ graphRect(_viewer) }, RectD());
    double x = 0., y = 0.;
    mine->getPosition(&x, &y);
    EXPECT_DOUBLE_EQ(x, placed.x()) << "the host left the viewer on Viewer1";
    EXPECT_DOUBLE_EQ(y, placed.y());
    EXPECT_EQ(alice.command("viewer Mine"), describeViewer(_app, "Mine")) << "the creator did not adopt the host's placement";
    EXPECT_EQ(peerYaml(alice), LiveSession::canonicalProjectYaml(_app->getProject()));
}

TEST_F(LiveSessionPersonalViewerTest, AViewerOnAFreeSpotStaysWhereItWasMade)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    double viewerX = 0., viewerY = 0.;
    _viewer->getPosition(&viewerX, &viewerY);
    const double freeY = viewerY + 10. * kNodeHeight;
    std::ostringstream freeSpot;
    freeSpot << "remake Mine " << viewerX << ' ' << freeY;
    ASSERT_EQ(alice.command(freeSpot.str()), "made Mine") << alice.output();
    ASSERT_TRUE(hostHasViewer("Mine", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    NodePtr mine = hostNode("Mine");
    ASSERT_NE(mine.get(), nullptr);
    double x = 0., y = 0.;
    mine->getPosition(&x, &y);
    EXPECT_DOUBLE_EQ(x, viewerX) << "the host moved a viewer that overlapped none";
    EXPECT_DOUBLE_EQ(y, freeY);
    EXPECT_EQ(alice.command("viewer Mine"), describeViewer(_app, "Mine"));
}

TEST_F(LiveSessionPersonalViewerTest, AMoveBeforeTheAcknowledgementStands)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    double viewerX = 0., viewerY = 0.;
    _viewer->getPosition(&viewerX, &viewerY);
    const double movedX = viewerX - 10. * kNodeWidth;
    const double movedY = viewerY + 10. * kNodeHeight;
    std::ostringstream onViewer1;
    onViewer1 << "remake Mine " << viewerX << ' ' << viewerY << " move " << movedX << ' ' << movedY;
    ASSERT_EQ(alice.command(onViewer1.str()), "made Mine") << alice.output();
    ASSERT_TRUE(hostHasViewer("Mine", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    NodePtr mine = hostNode("Mine");
    ASSERT_NE(mine.get(), nullptr);
    double x = 0., y = 0.;
    mine->getPosition(&x, &y);
    EXPECT_DOUBLE_EQ(x, movedX) << "the user's move was lost";
    EXPECT_DOUBLE_EQ(y, movedY);
    EXPECT_EQ(alice.command("viewer Mine"), describeViewer(_app, "Mine"));
}

TEST_F(LiveSessionPersonalViewerTest, AColourEditBeforeTheAcknowledgementEndsInSync)
{
    buildComp();
    const quint16 port = host();
    ASSERT_NE(port, 0);
    ASSERT_EQ(join(port, "alice"), "joined Viewer_alice") << _peers.back()->output();
    Peer& alice = *_peers.back();
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    double viewerX = 0., viewerY = 0.;
    _viewer->getPosition(&viewerX, &viewerY);
    std::ostringstream onViewer1;
    onViewer1 << "remake Mine " << viewerX << ' ' << viewerY << " colour";
    ASSERT_EQ(alice.command(onViewer1.str()), "made Mine") << alice.output();
    ASSERT_TRUE(hostHasViewer("Mine", "alice"));
    ASSERT_TRUE(quiesce()) << "the session did not settle";

    EXPECT_EQ(alice.command("viewer Mine"), describeViewer(_app, "Mine")) << "the creator and the host disagree on where the viewer is";
    EXPECT_EQ(peerYaml(alice), LiveSession::canonicalProjectYaml(_app->getProject()));
}
