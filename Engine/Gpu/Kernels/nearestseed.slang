// The exact nearest seed of every pixel of an extent, shared by the fill nodes' kernels: the
// nearest seed within each column, then the lower envelope of those along each row, the same
// integer arithmetic as EdgePushMath.h, so that the nearest seed and the lowest-index tie-break
// match the CPU exactly. It declares no shader parameters: a kernel imports it and passes its own
// buffers and its own seed test. The kernels that call it run one thread a line, in groups of 64.
//
// Both buffers hold four floats a pixel, tightly packed from the bottom row of the extent.

// Which pixels of the extent are seeds.
interface INearestSeedTest
{
    bool isSeed(int x, int y);
}

// The nearest seed within column x of a width x height extent, as its y in the first component
// of each pixel of outBuf, -1 for none, the lower one when two are equally near; the second
// component is scratch. One thread a column.
void nearestSeedColumn<T : INearestSeedTest>(T test, RWStructuredBuffer<float> outBuf, uint x, uint width, uint height)
{
    int last = -1;
    for (uint y = 0u; y < height; ++y) {
        const bool seed = test.isSeed(int(x), int(y));
        if (seed)
            last = int(y);
        const uint i = (y * width + x) * 4u;
        outBuf[i] = float(last);
        outBuf[i + 1u] = seed ? 1.0 : 0.0;
        outBuf[i + 2u] = 0.0;
        outBuf[i + 3u] = 0.0;
    }
    int next = -1;
    for (int y = int(height) - 1; y >= 0; --y) {
        const uint i = uint(y) * width + x;
        if (outBuf[i * 4u + 1u] != 0.0)
            next = y;
        const int lower = int(outBuf[i * 4u]);
        int nearest = lower;
        if (lower < 0)
            nearest = next;
        else if (next >= 0 && (next - y) < (y - lower))
            nearest = next;
        outBuf[i * 4u] = float(nearest);
    }
}

// The exact nearest seed of every pixel of row y, `width` pixels wide, from inBuf, the output of
// nearestSeedColumn(): its x and y in the first two components of each pixel of outBuf, -1 for
// none. The candidates of the columns are kept as the lower envelope of their squared distances, as
// EdgePushMath::nearestInRow() keeps them, the stack of the envelope held in the third and fourth
// components of the row's pixels, the candidate's x and the first x it is nearest from, which the
// results, written to the first two, leave alone. One thread a row.
void nearestSeedRow(StructuredBuffer<float> inBuf, RWStructuredBuffer<float> outBuf, uint y, uint width)
{
    const int w = int(width);
    const uint rowBase = y * width;
    int n = 0;
    for (int q = 0; q < w; ++q) {
        const int ys = int(inBuf[(rowBase + uint(q)) * 4u]);
        if (ys < 0)
            continue;
        const int gq = ys - int(y);
        const int aq = q * q + gq * gq;
        while (true) {
            if (n == 0) {
                outBuf[rowBase * 4u + 2u] = float(q);
                outBuf[rowBase * 4u + 3u] = 0.0;
                n = 1;
                break;
            }
            const uint top = (rowBase + uint(n - 1)) * 4u;
            const int v = int(outBuf[top + 2u]);
            const int start = int(outBuf[top + 3u]);
            const int yv = int(inBuf[(rowBase + uint(v)) * 4u]);
            const int gv = yv - int(y);
            const int av = v * v + gv * gv;
            const int d = aq - av;
            const int c = 2 * (q - v);
            int fl = d / c;
            if ((d % c) < 0)
                fl -= 1;
            const bool equalAtFloor = (d - fl * c) == 0;
            const int first = (equalAtFloor && ys < yv) ? fl : (fl + 1);
            if (first <= start) {
                n -= 1;
                continue;
            }
            if (first < w) {
                const uint at = (rowBase + uint(n)) * 4u;
                outBuf[at + 2u] = float(q);
                outBuf[at + 3u] = float(first);
                n += 1;
            }
            break;
        }
    }
    int k = 0;
    for (int x = 0; x < w; ++x) {
        const uint i = rowBase + uint(x);
        if (n == 0) {
            outBuf[i * 4u] = -1.0;
            outBuf[i * 4u + 1u] = -1.0;
            continue;
        }
        while (k + 1 < n && int(outBuf[(rowBase + uint(k + 1)) * 4u + 3u]) <= x)
            k += 1;
        const int sx = int(outBuf[(rowBase + uint(k)) * 4u + 2u]);
        outBuf[i * 4u] = float(sx);
        outBuf[i * 4u + 1u] = inBuf[(rowBase + uint(sx)) * 4u];
    }
}
