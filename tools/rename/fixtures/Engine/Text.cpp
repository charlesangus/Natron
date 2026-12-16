#include <string>

static int
countLines(const std::string& s)
{
    int nl = 0;
    for (char c : s) {
        if (c == '\n') {
            ++nl;
        }
    }
    return nl;
}

static const char* const kNewlineName = "nl";
static const char* const kLayoutName = "default.nl";
