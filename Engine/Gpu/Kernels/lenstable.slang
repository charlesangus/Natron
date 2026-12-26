// The ray sampling of LensTable::build (Engine/Nodes/Filter/LensTable.cpp), one task an object point:
// the chief-ray solve, the coarse grid over the front element, the window the rays that reach the
// stop pass through, and the fine grid over that window. The CPU fits the kernels to the fine grid's
// rays. Each pass mirrors the sampler's statements so that its rays land where the CPU's do; see
// opticsTrace.slang for where they can still differ. GpuLensTablePush in Engine/Gpu/GpuLensTable.h
// mirrors the parameters.

import opticsTrace;

// The header, then the lens as opticsTrace.slang lays it out.
StructuredBuffer<double> lens;
// kTaskWords a task.
StructuredBuffer<double> tasks;
// kSolvedWords a task.
RWStructuredBuffer<double> solved;
// One a ray of the coarse grid's upper half: whether it crossed the stop within reach.
RWStructuredBuffer<uint> coarseHits;
// kRayWords a ray of the fine grid's upper half.
RWStructuredBuffer<double> rays;
// kFlagWords a ray of the fine grid's upper half.
RWStructuredBuffer<uint> rayFlags;

struct LensTablePush
{
    uint surfaces;
    uint wavelengths;
    uint iorOffset;
    uint taskCount;
    uint grid;
    // Whether every row of the grids is traced, for tasks that are not mirror symmetric.
    uint fullRows;
};
[[vk::push_constant]] ConstantBuffer<LensTablePush> pc;

static const uint kHeaderImagePlaneZ = 0;
static const uint kHeaderSensorZ = 1;
static const uint kHeaderStopRadius = 2;
static const uint kHeaderPupilZ = 3;
static const uint kHeaderFocusDistance = 4;
static const uint kHeaderFocalLength = 5;
static const uint kHeaderFrontSemi = 6;
static const uint kHeaderReach = 7;
// The field radius in mm, then the pupil terms as opticsTrace.slang's kOpticsTerm* slots lay them out.
static const uint kHeaderFieldRadius = 8;
static const uint kHeaderTerms = 9;
// The x-z meridian's entrance pupil z and focal length, which a chief ray along the lens's x axis
// aims by.
static const uint kHeaderPupilZX = 9 + kOpticsTermWords;
static const uint kHeaderFocalLengthX = 10 + kOpticsTermWords;
static const uint kHeaderWords = 11 + kOpticsTermWords;

static const uint kTaskWavelength = 0;
static const uint kTaskU = 1;
static const uint kTaskHeight = 2;
static const uint kTaskGrid = 3;
// The field direction's frame, as LensGridJob::Task's cosine and sine.
static const uint kTaskCosine = 4;
static const uint kTaskSine = 5;
static const uint kTaskSymmetric = 6;
// A given task comes with its chief ray: whether there is one, and the solve.
static const uint kTaskChiefFound = 7;
static const uint kTaskObjX = 8;
static const uint kTaskObjY = 9;
static const uint kTaskFrontX = 10;
static const uint kTaskFrontY = 11;
static const uint kTaskChiefX = 12;
static const uint kTaskChiefY = 13;
// Whether the pupil terms shift this task's sensor plane.
static const uint kTaskPupil = 14;
// The colour channel of the pupil terms, which is not the wavelength index when the table is not in
// colour.
static const uint kTaskChannel = 15;
// Whether the build solved the chief ray, so that the kernel takes it as it is, found or not.
static const uint kTaskGiven = 16;
static const uint kTaskWords = 17;

static const uint kSolvedStatus = 0;
static const uint kSolvedObjX = 1;
static const uint kSolvedChiefX = 2;
static const uint kSolvedFrontX = 3;
static const uint kSolvedCentreX = 4;
static const uint kSolvedHalfX = 5;
static const uint kSolvedHalfY = 6;
static const uint kSolvedObjY = 7;
static const uint kSolvedChiefY = 8;
static const uint kSolvedFrontY = 9;
static const uint kSolvedCentreY = 10;
static const uint kSolvedWords = 12;

static const uint kRayStopX = 0;
static const uint kRayStopY = 1;
static const uint kRayHitX = 2;
static const uint kRayHitY = 3;
static const uint kRayFrontX = 4;
static const uint kRayFrontY = 5;
static const uint kRayWords = 6;

static const uint kFlagValid = 0;
static const uint kFlagBlockedLo = 1;
static const uint kFlagBlockedHi = 2;
static const uint kFlagWords = 3;

// The sampler's statuses.
static const double kTraced = 0.0l;
static const double kNoChief = 1.0l;
static const double kNoStop = 2.0l;

double header(uint word)
{
    return lens[word];
}

OpticsLens opticsLens()
{
    OpticsLens l;
    l.surfaces = pc.surfaces;
    l.surfaceOffset = kHeaderWords;
    l.wavelengths = pc.wavelengths;
    l.iorOffset = pc.iorOffset;
    l.imagePlaneZ = header(kHeaderImagePlaneZ);
    return l;
}

bool isFiniteValue(double v)
{
    return !isnan(v) && !isinf(v);
}

// LensTable.cpp's normalised(): a division by the length, unlike Optics'.
double3 sampleNormalised(double3 v)
{
    const double l = sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return double3(v.x / l, v.y / l, v.z / l);
}

struct SensorHit
{
    double x;
    double y;
    double stopX;
    double stopY;
    double frontX;
    double frontY;
    uint blockedLo;
    uint blockedHi;
};

// A frame turned by (cosine, sine) from the lens's: Channel's.
struct Turn
{
    double cosine;
    double sine;
    // Channel's pupil terms: whether they apply, the field radius in frame corners and the colour
    // channel.
    bool pupil;
    double field;
    uint channel;
};

bool turned(Turn turn)
{
    return turn.sine != 0.0l || turn.cosine != 1.0l;
}

// Channel::trace: the exit ray projected to the sensor plane, given and returned in turn's frame.
bool traceToSensor(double3 origin, double3 direction, uint wavelength, Turn turn, out SensorHit hit)
{
    hit.x = 0.0l;
    hit.y = 0.0l;
    hit.stopX = 0.0l;
    hit.stopY = 0.0l;
    hit.frontX = 0.0l;
    hit.frontY = 0.0l;
    hit.blockedLo = 0;
    hit.blockedHi = 0;
    double3 o = origin;
    double3 d = direction;
    if (turned(turn)) {
        o = double3(turn.cosine * origin.x - turn.sine * origin.y, turn.sine * origin.x + turn.cosine * origin.y, origin.z);
        d = double3(turn.cosine * direction.x - turn.sine * direction.y, turn.sine * direction.x + turn.cosine * direction.y,
                    direction.z);
    }
    const OpticsTraceResult r = opticsTraceSequential(lens, opticsLens(), o, d, wavelength);
    if (!r.valid || r.direction.z <= 1e-12l) {
        return false;
    }
    hit.stopX = r.stopX;
    hit.stopY = r.stopY;
    if (turned(turn)) {
        const double sx = hit.stopX;
        const double sy = hit.stopY;
        hit.stopX = turn.cosine * sx + turn.sine * sy;
        hit.stopY = -turn.sine * sx + turn.cosine * sy;
    }
    double z = header(kHeaderSensorZ);
    if (turn.pupil) {
        z = z + opticsPupilDeltaZ(lens, kHeaderTerms, hit.stopX, hit.stopY, turn.field, 0.0l, turn.channel);
    }
    const double t = (z - r.position.z) / r.direction.z;
    hit.x = r.position.x + t * r.direction.x;
    hit.y = r.position.y + t * r.direction.y;
    hit.frontX = r.frontX;
    hit.frontY = r.frontY;
    hit.blockedLo = r.blockedLo;
    hit.blockedHi = r.blockedHi;
    if (turned(turn)) {
        const double fx = hit.frontX;
        const double fy = hit.frontY;
        hit.frontX = turn.cosine * fx + turn.sine * fy;
        hit.frontY = -turn.sine * fx + turn.cosine * fy;
        const double px = hit.x;
        const double py = hit.y;
        hit.x = turn.cosine * px + turn.sine * py;
        hit.y = -turn.sine * px + turn.cosine * py;
    }
    return true;
}

// Where the ray from (X, 0, zObj) at slope crosses the stop, in mm; false where it does not get
// through. A ray that gets through updates hit even when the crossing is not finite, as on the CPU.
bool stopMm(double X, double zObj, double slope, uint wavelength, Turn turn, out double value, inout SensorHit hit)
{
    value = 0.0l;
    SensorHit h;
    if (!traceToSensor(double3(X, 0.0l, zObj), sampleNormalised(double3(slope, 0.0l, 1.0l)), wavelength, turn, h)) {
        return false;
    }
    hit = h;
    value = hit.stopX * header(kHeaderStopRadius);
    return isFiniteValue(value);
}

// The sampler's kImageHeightToleranceMm.
static const double kImageHeightTolerance = 1e-6l;

// The last chief ray solved, as the sampler's lastX and lastAimX: its object height, and where it
// crosses the plane the aims are taken at.
struct LastChief
{
    bool found;
    double x;
    double aimX;
    // The rays the task's search has traced.
    uint traced;
};

// The rays a task's search may trace before it reports no chief ray and leaves the point to the
// CPU's sampler. A search that reaches its point ends inside this even at the edge of a wide
// anamorphic lens's image circle, while giving up on a point past the edge can take tens of
// thousands, one after another in one thread: long enough to hold up the device, or have the driver
// reset it.
static const uint kChiefTraces = 8192;
// The sampler's walkOut() gives up below this step.
static const double kMinWalkStep = 1.0l / 256.0l;

bool searchSpent(LastChief lastChief)
{
    return lastChief.traced >= kChiefTraces;
}

// stopMm at slope, retried up to `retries` times until a ray gets through: with the slope halved
// towards anchor, or for the first aim scaled by 0.85 and then, once a chief ray has been solved, at
// the slope anchor.
bool seekStop(double X, double zObj, uint wavelength, Turn turn, inout double slope, double anchor, int retries,
              bool first, inout LastChief lastChief, out double value, inout SensorHit hit)
{
    value = 0.0l;
    const int last = first && lastChief.found ? retries + 1 : retries;
    for (int h = 0; h <= last && !searchSpent(lastChief); ++h) {
        ++lastChief.traced;
        if (h > 0) {
            slope = h > retries ? anchor : (first ? slope * 0.85l : 0.5l * (anchor + slope));
        }
        if (stopMm(X, zObj, slope, wavelength, turn, value, hit)) {
            return true;
        }
    }
    return false;
}

static const int kAimFirst = 0;
static const int kAimSecond = 1;
static const int kAimSecant = 2;
static const int kAimFinal = 3;

// The sampler's chiefAt(): the ray from (X, 0, zObj) through the stop centre, by secant on its slope.
// Its retries and secant steps run as one loop over phases, so the trace is inlined once.
bool chiefAt(double X, double zObj, uint wavelength, Turn turn, inout LastChief lastChief, out double hImg, out double frontX)
{
    hImg = 0.0l;
    frontX = 0.0l;
    SensorHit hit;
    hit.x = 0.0l;
    hit.y = 0.0l;
    hit.stopX = 0.0l;
    hit.stopY = 0.0l;
    hit.frontX = 0.0l;
    hit.frontY = 0.0l;
    hit.blockedLo = 0;
    hit.blockedHi = 0;
    const double aimDepth = header(turn.sine == 0.0l ? kHeaderPupilZX : kHeaderPupilZ) - zObj;
    double s0 = -X / aimDepth;
    double s1 = 0.0l;
    double f0 = 0.0l;
    double f1 = 0.0l;
    int it = 0;
    int phase = kAimFirst;
    for (;;) {
        double slope = s1;
        double anchor = s1;
        int retries = 0;
        if (phase == kAimFirst) {
            slope = s0;
            anchor = (lastChief.aimX - X) / aimDepth;
            retries = 12;
        } else if (phase == kAimSecond) {
            slope = s0 * 0.995l - 1e-6l;
            anchor = s0;
            retries = 20;
        } else if (phase == kAimSecant) {
            slope = s1 - f1 * (s1 - s0) / (f1 - f0);
            retries = 20;
        }
        double f;
        const bool ok = seekStop(X, zObj, wavelength, turn, slope, anchor, retries, phase == kAimFirst, lastChief, f, hit);
        if (!ok) {
            return false;
        }
        if (phase == kAimFirst) {
            s0 = slope;
            f0 = f;
            phase = kAimSecond;
            continue;
        }
        if (phase == kAimFinal) {
            break;
        }
        if (phase == kAimSecant) {
            s0 = s1;
            f0 = f1;
            ++it;
        }
        s1 = slope;
        f1 = f;
        phase = it < 20 && abs(f1) > 1e-9l && f1 != f0 ? kAimSecant : kAimFinal;
    }
    hImg = hit.x;
    const double3 dd = sampleNormalised(double3(s1, 0.0l, 1.0l));
    const double tf = (0.0l - zObj) / dd.z;
    frontX = X + tf * dd.x;
    lastChief.found = true;
    lastChief.x = X;
    lastChief.aimX = X + s1 * aimDepth;
    return true;
}

// The sampler's chief(): chiefAt() at X, and where that finds no ray its walkOut() from the last
// chief ray solved. One loop holds both, so chiefAt() is inlined once.
bool chief(double X, double zObj, uint wavelength, Turn turn, inout LastChief lastChief, out double hImg, out double frontX)
{
    hImg = 0.0l;
    frontX = 0.0l;
    double from = X;
    double t = 0.0l;
    double tn = 1.0l;
    double walkStep = 0.5l;
    bool reached = false;
    for (int k = 0; k <= 32 && !reached && walkStep >= kMinWalkStep && !searchSpent(lastChief); ++k) {
        const bool solved = chiefAt(tn < 1.0l ? from + tn * (X - from) : X, zObj, wavelength, turn, lastChief, hImg, frontX);
        if (k == 0) {
            reached = solved;
            if (!solved && !lastChief.found) {
                break;
            }
            from = lastChief.x;
        } else if (solved) {
            t = tn;
            walkStep *= 2.0l;
            reached = t >= 1.0l;
        } else {
            walkStep *= 0.5l;
        }
        tn = opticsMin(1.0l, t + walkStep);
    }
    return reached;
}

double taskWord(uint task, uint word)
{
    return tasks[task * kTaskWords + word];
}

double solvedWord(uint task, uint word)
{
    return solved[task * kSolvedWords + word];
}

Turn taskTurn(uint task)
{
    Turn turn;
    turn.cosine = taskWord(task, kTaskCosine);
    turn.sine = taskWord(task, kTaskSine);
    turn.pupil = taskWord(task, kTaskPupil) != 0.0l;
    turn.field = taskWord(task, kTaskHeight) / header(kHeaderFieldRadius);
    turn.channel = uint(taskWord(task, kTaskChannel));
    return turn;
}

bool symmetricTask(uint task)
{
    return taskWord(task, kTaskSymmetric) != 0.0l;
}

double objectZ(uint task)
{
    const double d = header(kHeaderFocusDistance) / (1.0l - taskWord(task, kTaskU));
    return header(kHeaderPupilZ) - d;
}

static const int kSolveFirst = 0;
static const int kSolveSecond = 1;
static const int kSolveSecant = 2;
static const int kSolveAxis = 3;

// One thread a task: the object point whose chief ray images at the task's height, by secant on its
// height. Like chief(), one loop over phases.
[numthreads(64, 1, 1)]
void lenstable_chief(uint3 id: SV_DispatchThreadID)
{
    const uint task = id.x;
    if (task >= pc.taskCount) {
        return;
    }
    const uint wavelength = uint(taskWord(task, kTaskWavelength));
    const double hTarget = taskWord(task, kTaskHeight);
    const double d = header(kHeaderFocusDistance) / (1.0l - taskWord(task, kTaskU));
    const double zObj = header(kHeaderPupilZ) - d;
    const uint base = task * kSolvedWords;
    for (uint w = 0; w < kSolvedWords; ++w) {
        solved[base + w] = 0.0l;
    }
    solved[base + kSolvedStatus] = kNoChief;
    if (taskWord(task, kTaskGiven) != 0.0l) {
        if (taskWord(task, kTaskChiefFound) == 0.0l) {
            return;
        }
        solved[base + kSolvedObjX] = taskWord(task, kTaskObjX);
        solved[base + kSolvedObjY] = taskWord(task, kTaskObjY);
        solved[base + kSolvedFrontX] = taskWord(task, kTaskFrontX);
        solved[base + kSolvedFrontY] = taskWord(task, kTaskFrontY);
        solved[base + kSolvedChiefX] = taskWord(task, kTaskChiefX);
        solved[base + kSolvedChiefY] = taskWord(task, kTaskChiefY);
        solved[base + kSolvedStatus] = kTraced;
        return;
    }
    const Turn turn = taskTurn(task);
    double X0 = hTarget * d / header(turn.sine == 0.0l ? kHeaderFocalLengthX : kHeaderFocalLength);
    double X1 = 0.0l;
    double X2 = 0.0l;
    double h0c = 0.0l;
    double h1c = 0.0l;
    double f1x = 0.0l;
    double dir0 = 0.0l;
    int it = 0;
    int halvings = 0;
    LastChief lastChief;
    lastChief.found = false;
    lastChief.x = 0.0l;
    lastChief.aimX = 0.0l;
    lastChief.traced = 0;
    int phase = hTarget > 0.0l ? kSolveFirst : kSolveAxis;
    for (;;) {
        const double X = phase == kSolveFirst ? X0 : (phase == kSolveSecond ? X1 : (phase == kSolveSecant ? X2 : 0.0l));
        double hq;
        double fq;
        const bool ok = chief(X, zObj, wavelength, turn, lastChief, hq, fq);
        if (!ok && searchSpent(lastChief)) {
            return;
        }
        if (phase == kSolveAxis) {
            if (!ok) {
                return;
            }
            solved[base + kSolvedChiefX] = hq;
            break;
        }
        if (phase == kSolveFirst) {
            if (!ok) {
                // The paraxial object height can be past where any ray from it is aimed through.
                if (halvings < 12) {
                    X0 *= 0.85l;
                    ++halvings;
                    continue;
                }
                return;
            }
            h0c = hq;
            X1 = X0 * 1.02l;
            phase = kSolveSecond;
            continue;
        }
        if (phase == kSolveSecond) {
            if (!ok) {
                return;
            }
            h1c = hq;
            f1x = fq;
            dir0 = (h1c - h0c) / (X1 - X0);
        } else {
            if (!ok) {
                if (halvings < 16) {
                    X2 = 0.5l * (X1 + X2);
                    ++halvings;
                    continue;
                }
                return;
            }
            X0 = X1;
            h0c = h1c;
            X1 = X2;
            h1c = hq;
            f1x = fq;
            ++it;
        }
        if (it < 20 && abs(h1c - hTarget) > kImageHeightTolerance && h1c != h0c) {
            X2 = X1 - (h1c - hTarget) * (X1 - X0) / (h1c - h0c);
            halvings = 0;
            phase = kSolveSecant;
            continue;
        }
        // Not reached, or reached past the lens's largest image height, where the image folds back.
        if (abs(h1c - hTarget) > 1e-3l * opticsMax(1.0l, hTarget) || (h1c - h0c) / (X1 - X0) * dir0 <= 0.0l) {
            return;
        }
        solved[base + kSolvedObjX] = X1;
        solved[base + kSolvedChiefX] = h1c;
        solved[base + kSolvedFrontX] = f1x;
        break;
    }
    solved[base + kSolvedStatus] = kTraced;
}

// Rows grid / 2 .. grid - 1 of each task's grid, the half the sampler traces of a symmetric task,
// or with fullRows every row; ray k of the dispatch is task k / (rows * grid).
uint dispatchRows()
{
    return pc.fullRows != 0 ? pc.grid : pc.grid - pc.grid / 2;
}

uint firstRow()
{
    return pc.fullRows != 0 ? 0 : pc.grid / 2;
}

bool gridRay(uint k, out uint task, out uint gx, out uint gy, out uint slot)
{
    const uint perTask = dispatchRows() * pc.grid;
    task = k / perTask;
    slot = k % perTask;
    gy = firstRow() + slot / pc.grid;
    gx = slot % pc.grid;
    return task < pc.taskCount;
}

// A symmetric task's rows below the axis, which the sampler mirrors rather than traces.
bool mirroredRow(uint task, uint gy)
{
    return symmetricTask(task) && gy < pc.grid / 2;
}

bool wantsGrid(uint task)
{
    return solvedWord(task, kSolvedStatus) == kTraced && taskWord(task, kTaskGrid) != 0.0l;
}

double gridX(double cx, double hx, uint gx)
{
    return cx + hx * (2.0l * (double(gx) + 0.5l) / double(pc.grid) - 1.0l);
}

double gridY(double hy, uint gy)
{
    return hy * (2.0l * (double(gy) + 0.5l) / double(pc.grid) - 1.0l);
}

// One thread a ray of the coarse grids' upper halves, over 1.6 front semi-diameters around the chief
// ray's front crossing.
[numthreads(64, 1, 1)]
void lenstable_coarse(uint3 id: SV_DispatchThreadID)
{
    uint task;
    uint gx;
    uint gy;
    uint slot;
    if (!gridRay(id.x, task, gx, gy, slot)) {
        return;
    }
    coarseHits[id.x] = 0;
    if (!wantsGrid(task) || mirroredRow(task, gy)) {
        return;
    }
    const double gr = 1.6l * header(kHeaderFrontSemi);
    const double X = solvedWord(task, kSolvedObjX);
    const double Y = solvedWord(task, kSolvedObjY);
    const double zObj = objectZ(task);
    const double fx = gridX(solvedWord(task, kSolvedFrontX), gr, gx);
    double fy = gridY(gr, gy);
    if (!symmetricTask(task)) {
        fy += solvedWord(task, kSolvedFrontY);
    }
    SensorHit hit;
    const uint wavelength = uint(taskWord(task, kTaskWavelength));
    if (!traceToSensor(double3(X, Y, zObj), sampleNormalised(double3(fx - X, fy - Y, 0.0l - zObj)), wavelength,
                       taskTurn(task), hit)) {
        return;
    }
    const double reach = header(kHeaderReach);
    if (hit.stopX * hit.stopX + hit.stopY * hit.stopY <= reach * reach) {
        coarseHits[id.x] = 1;
    }
}

// One thread a task: the fine grid's window, the coarse rays within reach widened by a coarse cell.
[numthreads(64, 1, 1)]
void lenstable_bounds(uint3 id: SV_DispatchThreadID)
{
    const uint task = id.x;
    if (task >= pc.taskCount || !wantsGrid(task)) {
        return;
    }
    const double gr = 1.6l * header(kHeaderFrontSemi);
    const double cx = solvedWord(task, kSolvedFrontX);
    const bool symmetric = symmetricTask(task);
    const double cy = symmetric ? 0.0l : solvedWord(task, kSolvedFrontY);
    const uint perTask = dispatchRows() * pc.grid;
    double bx0 = 1e30l;
    double bx1 = -1e30l;
    double by0 = 1e30l;
    double by1 = symmetric ? 0.0l : -1e30l;
    for (uint slot = 0; slot < perTask; ++slot) {
        const uint gy = firstRow() + slot / pc.grid;
        if (mirroredRow(task, gy) || coarseHits[task * perTask + slot] == 0) {
            continue;
        }
        const double fx = gridX(cx, gr, slot % pc.grid);
        const double fy = gridY(gr, gy);
        bx0 = opticsMin(bx0, fx);
        bx1 = opticsMax(bx1, fx);
        if (symmetric) {
            by1 = opticsMax(by1, abs(fy));
        } else {
            by0 = opticsMin(by0, fy + cy);
            by1 = opticsMax(by1, fy + cy);
        }
    }
    const uint base = task * kSolvedWords;
    if (bx1 < bx0) {
        solved[base + kSolvedStatus] = kNoStop;
        return;
    }
    const double cell = 2.0l * gr / double(pc.grid);
    solved[base + kSolvedCentreX] = 0.5l * (bx0 + bx1);
    solved[base + kSolvedHalfX] = 0.5l * (bx1 - bx0) + cell;
    if (symmetric) {
        solved[base + kSolvedHalfY] = by1 + cell;
    } else {
        solved[base + kSolvedCentreY] = 0.5l * (by0 + by1);
        solved[base + kSolvedHalfY] = 0.5l * (by1 - by0) + cell;
    }
}

// One thread a ray of the fine grids' upper halves.
[numthreads(64, 1, 1)]
void lenstable_fine(uint3 id: SV_DispatchThreadID)
{
    uint task;
    uint gx;
    uint gy;
    uint slot;
    if (!gridRay(id.x, task, gx, gy, slot)) {
        return;
    }
    const uint ray = id.x * kRayWords;
    const uint flag = id.x * kFlagWords;
    for (uint w = 0; w < kRayWords; ++w) {
        rays[ray + w] = 0.0l;
    }
    for (uint w = 0; w < kFlagWords; ++w) {
        rayFlags[flag + w] = 0;
    }
    if (!wantsGrid(task) || mirroredRow(task, gy)) {
        return;
    }
    const double X = solvedWord(task, kSolvedObjX);
    const double Y = solvedWord(task, kSolvedObjY);
    const double zObj = objectZ(task);
    const double fx = gridX(solvedWord(task, kSolvedCentreX), solvedWord(task, kSolvedHalfX), gx);
    double fy = gridY(solvedWord(task, kSolvedHalfY), gy);
    if (!symmetricTask(task)) {
        fy += solvedWord(task, kSolvedCentreY);
    }
    SensorHit hit;
    const uint wavelength = uint(taskWord(task, kTaskWavelength));
    if (!traceToSensor(double3(X, Y, zObj), sampleNormalised(double3(fx - X, fy - Y, 0.0l - zObj)), wavelength,
                       taskTurn(task), hit)) {
        return;
    }
    rays[ray + kRayStopX] = hit.stopX;
    rays[ray + kRayStopY] = hit.stopY;
    rays[ray + kRayHitX] = hit.x - solvedWord(task, kSolvedChiefX);
    rays[ray + kRayHitY] = hit.y - solvedWord(task, kSolvedChiefY);
    rays[ray + kRayFrontX] = hit.frontX;
    rays[ray + kRayFrontY] = hit.frontY;
    rayFlags[flag + kFlagValid] = 1;
    rayFlags[flag + kFlagBlockedLo] = hit.blockedLo;
    rayFlags[flag + kFlagBlockedHi] = hit.blockedHi;
}
