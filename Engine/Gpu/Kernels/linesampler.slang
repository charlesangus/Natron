// The sampling of a segment shared by VectorBlur and EdgePushVector: the twin of LineSampler in
// Engine/Nodes/Filter/LineSampler.h, in the same float arithmetic, so that both sides sample the
// same points with the same weights. It declares no shader parameters.

// LineSampler::steps(): one step a pixel of length, within [minSteps, maxSteps].
int lineSteps(float length, int minSteps, int maxSteps)
{
    return min(maxSteps, max(minSteps, int(ceil(length))));
}

// LineSampler::stepPosition(): the centre of step i of n, as a fraction of the segment.
float lineStepPosition(int i, int n)
{
    return (float(i) + 0.5) / float(n);
}

// LineSampler::Bilinear: the pixel corner and its right, upper and upper-right neighbours, with
// their weights in that order.
struct LineTap
{
    int2 corner;
    float4 weights;
}

// LineSampler::bilinear(): the tap at (sx, sy), pixel (x, y) being centred on (x + 0.5, y + 0.5).
LineTap lineTap(float sx, float sy)
{
    const float gx = sx - 0.5;
    const float gy = sy - 0.5;
    const float x0f = floor(gx);
    const float y0f = floor(gy);
    const float ax = gx - x0f;
    const float ay = gy - y0f;
    LineTap t;
    t.corner = int2(int(x0f), int(y0f));
    t.weights = float4((1.0 - ax) * (1.0 - ay), ax * (1.0 - ay), (1.0 - ax) * ay, ax * ay);
    return t;
}
