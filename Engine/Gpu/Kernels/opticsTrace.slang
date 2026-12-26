// Sequential ray tracing through a lens prescription in double precision: the GPU twin of
// Optics::TraceSystem::traceSequential (Engine/Optics/Trace.cpp). Every expression keeps the CPU's
// operand order and std::min/std::max's NaN behaviour, and the kernels that import this module build
// with -fp-mode precise, so a ray rounds as it does on the CPU but where Vulkan's sqrt or division
// does not round correctly, and where std::hypot is replaced by the plain square root.
// Floating literals carry the l suffix: an unsuffixed one is a float, rounded before it meets a double.
//
// A lens is a run of doubles in a buffer. Each surface takes kOpticsSurfaceWords of them from
// OpticsLens.surfaceOffset on, laid out as the kOpticsSurface* indices say; a surface's asphere
// coefficients (a toroid's y polynomial) sit at its kOpticsSurfaceCoefStart index, and the index of
// the medium after surface s at wavelength w at iorOffset + s * wavelengths + w.

static const uint kOpticsPlane = 0;
static const uint kOpticsSphere = 1;
static const uint kOpticsEvenAsphere = 2;
static const uint kOpticsOddAsphere = 3;
// Curved in y z only, and in x z only.
static const uint kOpticsCylinderX = 4;
static const uint kOpticsCylinderY = 5;
static const uint kOpticsBiconic = 6;
static const uint kOpticsToroidal = 7;

static const uint kOpticsSurfaceKind = 0;
static const uint kOpticsSurfaceIsStop = 1;
static const uint kOpticsSurfaceVertexZ = 2;
static const uint kOpticsSurfaceCentreZ = 3;
static const uint kOpticsSurfaceCurvature = 4;
static const uint kOpticsSurfaceConic = 5;
static const uint kOpticsSurfaceSemi = 6;
static const uint kOpticsSurfaceCoefStart = 7;
static const uint kOpticsSurfaceCoefCount = 8;
static const uint kOpticsSurfaceCurvatureX = 9;
static const uint kOpticsSurfaceConicX = 10;
static const uint kOpticsSurfaceRotationRadius = 11;
static const uint kOpticsSurfaceWords = 12;

static const double kOpticsBehindTolerance = 1e-9l;
static const int kOpticsAsphereIterations = 12;
static const double kOpticsAsphereTolerance = 1e-7l;
static const double kOpticsNewtonMinDistance = 1e-6l;
static const int kOpticsBaseEvaluations = 20;

struct OpticsLens
{
    uint surfaces;
    uint surfaceOffset;
    uint wavelengths;
    uint iorOffset;
    double imagePlaneZ;
};

struct OpticsTraceResult
{
    bool valid;
    double3 position;
    double3 direction;
    // Where the ray crossed the stop, in stop semi-diameters.
    double stopX;
    double stopY;
    // Where the ray crossed the first surface, in that surface's semi-diameters.
    double frontX;
    double frontY;
    // Bit i of the 64-bit mask, low word then high: the ray crossed surface i outside its
    // semi-diameter.
    uint blockedLo;
    uint blockedHi;
};

// std::max and std::min, which return the first argument when the comparison fails on a NaN.
double opticsMax(double a, double b)
{
    return (a < b) ? b : a;
}

double opticsMin(double a, double b)
{
    return (b < a) ? b : a;
}

// dot() may be lowered to fused multiply-adds; the CPU never fuses.
double opticsDot(double3 a, double3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

double3 opticsScale(double3 a, double s)
{
    return double3(a.x * s, a.y * s, a.z * s);
}

// Optics' normalised(): a multiply by the reciprocal, and a zero vector left alone.
double3 opticsNormalised(double3 a)
{
    const double l = sqrt(opticsDot(a, a));
    return l > 0.0l ? opticsScale(a, 1.0l / l) : a;
}

double opticsSurface(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, uint word)
{
    return lensBuf[lens.surfaceOffset + surface * kOpticsSurfaceWords + word];
}

// TraceSystem::ior(): surface -1 is the object-space air.
double opticsIor(StructuredBuffer<double> lensBuf, OpticsLens lens, int surface, uint wavelength)
{
    if (surface < 0) {
        return 1.0l;
    }
    return lensBuf[lens.iorOffset + uint(surface) * lens.wavelengths + wavelength];
}

double3 opticsFaceAgainst(double3 direction, double3 normal)
{
    return opticsDot(normal, direction) > 0.0l ? opticsScale(normal, -1.0l) : normal;
}

// A virtual plane takes the ray's crossing on either side of its position: it does not refract, so a
// gap printed negative can put it behind the surface before.
bool opticsIntersectPlane(double3 position, double3 direction, double z, bool virtualPlane, out double3 hit,
                          out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    if (direction.z == 0.0l) {
        return false;
    }
    const double t = (z - position.z) / direction.z;
    if (t < -kOpticsBehindTolerance && !virtualPlane) {
        return false;
    }
    hit = position + opticsScale(direction, t);
    normal = opticsFaceAgainst(direction, normal);
    return true;
}

// Of the two roots, the one on the vertex's side of the centre.
bool opticsIntersectSphere(double3 position, double3 direction, double centreZ, double radius, out double3 hit,
                           out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    const double3 o = double3(position.x, position.y, position.z - centreZ);
    const double a = opticsDot(direction, direction);
    if (a < 1e-16l) {
        return false;
    }
    const double b = opticsDot(o, direction) / a;
    const double c = (opticsDot(o, o) - radius * radius) / a;
    const double disc = b * b - c;
    if (disc < 0.0l) {
        return false;
    }
    const double root = sqrt(disc);
    for (int k = 0; k < 2; ++k) {
        const double t = k == 0 ? -b - root : -b + root;
        if (t < -kOpticsBehindTolerance) {
            continue;
        }
        const double3 p = position + opticsScale(direction, t);
        if ((p.z - centreZ) * radius > 0.0l) {
            continue;
        }
        hit = p;
        normal = opticsFaceAgainst(direction, opticsNormalised(double3(p.x, p.y, p.z - centreZ)));
        return true;
    }
    return false;
}

// intersectQuadric(): the sphere with x or y masked off, which is a cylinder along that axis.
bool opticsIntersectCylinder(double3 position, double3 direction, double centreZ, double radius, double maskX,
                             double maskY, out double3 hit, out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    const double3 o = double3(position.x * maskX, position.y * maskY, position.z - centreZ);
    const double3 d = double3(direction.x * maskX, direction.y * maskY, direction.z);
    const double a = opticsDot(d, d);
    if (a < 1e-16l) {
        return false;
    }
    const double b = opticsDot(o, d) / a;
    const double c = (opticsDot(o, o) - radius * radius) / a;
    const double disc = b * b - c;
    if (disc < 0.0l) {
        return false;
    }
    const double root = sqrt(disc);
    for (int k = 0; k < 2; ++k) {
        const double t = k == 0 ? -b - root : -b + root;
        if (t < -kOpticsBehindTolerance) {
            continue;
        }
        const double3 p = position + opticsScale(direction, t);
        if ((p.z - centreZ) * radius > 0.0l) {
            continue;
        }
        hit = p;
        normal = opticsFaceAgainst(direction, opticsNormalised(double3(p.x * maskX, p.y * maskY, p.z - centreZ)));
        return true;
    }
    return false;
}

double opticsAsphereSag(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double r)
{
    const double c = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double conic = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    const double r2 = r * r;
    double sag = 0.0l;
    if (c != 0.0l) {
        const double radicand = opticsMax(0.0l, 1.0l - (1.0l + conic) * c * c * r2);
        sag = c * r2 / (1.0l + sqrt(radicand));
    }
    const bool odd = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceKind)) == kOpticsOddAsphere;
    const double x = odd ? r : r2;
    const uint start = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefStart));
    const int count = int(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefCount));
    double poly = 0.0l;
    for (int i = count - 1; i >= 0; --i) {
        poly = poly * x + lensBuf[start + uint(i)];
    }
    return sag + poly * x;
}

double opticsAsphereSlope(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double r)
{
    const double c = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double conic = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    const double r2 = r * r;
    double slope = 0.0l;
    if (c != 0.0l) {
        const double root = sqrt(opticsMax(0.0l, 1.0l - (1.0l + conic) * c * c * r2));
        slope = c * r / opticsMax(root, 1e-9l);
    }
    const bool odd = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceKind)) == kOpticsOddAsphere;
    const double x = odd ? r : r2;
    const uint start = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefStart));
    const int count = int(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefCount));
    double poly = 0.0l;
    for (int i = count - 1; i >= 0; --i) {
        const double power = odd ? double(i) + 1.0l : 2.0l * double(i) + 2.0l;
        poly = poly * x + power * lensBuf[start + uint(i)];
    }
    return slope + (odd ? poly : poly * r);
}

struct OpticsSagSlope
{
    double sag;
    double dx;
    double dy;
    // False past the edge of the conic, where the sag has no value and is clamped.
    bool inside;
};

OpticsSagSlope opticsAsphereSagSlope(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double x, double y)
{
    const double c = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double conic = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    const double r = sqrt(x * x + y * y);
    const double slope = r > 1e-12l ? opticsAsphereSlope(lensBuf, lens, surface, r) / r : 0.0l;
    OpticsSagSlope out;
    out.sag = opticsAsphereSag(lensBuf, lens, surface, r);
    out.dx = slope * x;
    out.dy = slope * y;
    out.inside = (1.0l + conic) * c * c * r * r < 1.0l;
    return out;
}

OpticsSagSlope opticsBiconicSag(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double x, double y)
{
    const double cx = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvatureX);
    const double cy = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double kx = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConicX);
    const double ky = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    const double x2 = x * x;
    const double y2 = y * y;
    const double numerator = cx * x2 + cy * y2;
    const double radicand = 1.0l - (1.0l + kx) * cx * cx * x2 - (1.0l + ky) * cy * cy * y2;
    const double root = sqrt(opticsMax(0.0l, radicand));
    const double denominator = 1.0l + root;
    const double rootFloor = opticsMax(root, 1e-9l);
    const double spread = numerator / (rootFloor * denominator * denominator);
    OpticsSagSlope out;
    out.sag = numerator / denominator;
    out.dx = 2.0l * cx * x / denominator + spread * (1.0l + kx) * cx * cx * x;
    out.dy = 2.0l * cy * y / denominator + spread * (1.0l + ky) * cy * cy * y;
    out.inside = radicand > 0.0l;
    return out;
}

OpticsSagSlope opticsToroidalSag(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double x, double y)
{
    const double c = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double conic = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    const double y2 = y * y;
    double curve = 0.0l;
    double curveSlope = 0.0l;
    bool inside = true;
    if (c != 0.0l) {
        const double radicand = 1.0l - (1.0l + conic) * c * c * y2;
        const double root = sqrt(opticsMax(0.0l, radicand));
        inside = radicand > 0.0l;
        curve = c * y2 / (1.0l + root);
        curveSlope = c * y / opticsMax(root, 1e-9l);
    }
    const uint start = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefStart));
    const int count = int(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCoefCount));
    double poly = 0.0l;
    double polySlope = 0.0l;
    for (int i = count - 1; i >= 0; --i) {
        const double coefficient = lensBuf[start + uint(i)];
        poly = poly * y2 + coefficient;
        polySlope = polySlope * y2 + (2.0l * double(i) + 2.0l) * coefficient;
    }
    curve = curve + poly * y2;
    curveSlope = curveSlope + polySlope * y;
    OpticsSagSlope out;
    out.sag = curve;
    out.dx = 0.0l;
    out.dy = curveSlope;
    out.inside = inside;
    const double R = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceRotationRadius);
    if (R == 0.0l) {
        return out;
    }
    const double rho = R - curve;
    const double root = sqrt(opticsMax(0.0l, rho * rho - x * x));
    const double side = R > 0.0l ? 1.0l : -1.0l;
    const double rootFloor = opticsMax(root, 1e-9l);
    out.sag = R - side * root;
    out.dx = side * x / rootFloor;
    out.dy = side * rho * curveSlope / rootFloor;
    out.inside = inside && rho * R > 0.0l && rho * rho > x * x;
    return out;
}

OpticsSagSlope opticsFreeformSag(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double x, double y)
{
    if (uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceKind)) == kOpticsBiconic) {
        return opticsBiconicSag(lensBuf, lens, surface, x, y);
    }
    return opticsToroidalSag(lensBuf, lens, surface, x, y);
}

// The quadric base.x x^2 + base.y y^2 + base.z z^2 = 2 z of freeformBase() in Trace.cpp, and of its
// aspheres.
double3 opticsBaseQuadric(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, bool asphere)
{
    const double cy = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    const double conicY = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic);
    double cx = cy;
    double conicX = conicY;
    if (!asphere) {
        const bool biconic = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceKind)) == kOpticsBiconic;
        const double R = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceRotationRadius);
        cx = biconic ? opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvatureX) : 0.0l;
        if (!biconic && R != 0.0l) {
            cx = 1.0l / R;
        }
        conicX = biconic ? opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConicX) : 0.0l;
    }
    return double3(cx, cy, abs(cx) > abs(cy) ? (1.0l + conicX) * cx : (1.0l + conicY) * cy);
}

double opticsDistanceToBase(double3 position, double3 direction, double vertexZ, double3 base)
{
    const double toPlane = (vertexZ - position.z) / direction.z;
    const double x = position.x + toPlane * direction.x;
    const double y = position.y + toPlane * direction.y;
    const double a = base.x * direction.x * direction.x + base.y * direction.y * direction.y
                     + base.z * direction.z * direction.z;
    const double b = base.x * x * direction.x + base.y * y * direction.y - direction.z;
    const double g = base.x * x * x + base.y * y * y;
    const double disc = b * b - a * g;
    double fromPlane = 0.0l;
    if (disc < 0.0l) {
        fromPlane = -b / a;
    } else {
        const double root = sqrt(disc);
        const double q = b > 0.0l ? -b - root : -b + root;
        if (q != 0.0l) {
            fromPlane = g / q;
        }
    }
    return toPlane + fromPlane;
}

// intersectFromBase(): Newton's method from the base conic, for a ray it loses from the vertex plane.
bool opticsIntersectFromBase(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, bool asphere,
                             double3 position, double3 direction, double vertexZ, inout double distance)
{
    double t = opticsDistanceToBase(position, direction, vertexZ, opticsBaseQuadric(lensBuf, lens, surface, asphere));
    double step = 0.0l;
    bool found = false;
    for (int evaluation = 0; evaluation < kOpticsBaseEvaluations; ++evaluation) {
        const double3 p = position + opticsScale(direction, t + step);
        const OpticsSagSlope f = asphere ? opticsAsphereSagSlope(lensBuf, lens, surface, p.x, p.y)
                                         : opticsFreeformSag(lensBuf, lens, surface, p.x, p.y);
        if (!f.inside) {
            if (step == 0.0l) {
                break;
            }
            step *= 0.5l;
            continue;
        }
        t += step;
        const double residual = p.z - (vertexZ + f.sag);
        const double rate = direction.z - (f.dx * direction.x + f.dy * direction.y);
        if (abs(rate) < 1e-12l) {
            break;
        }
        step = -residual / rate;
        if (abs(residual) < kOpticsAsphereTolerance) {
            distance = t + step;
            found = distance >= kOpticsNewtonMinDistance && rate * direction.z > 0.0l;
            break;
        }
        step = opticsMax(-10.0l, opticsMin(10.0l, step));
    }
    return found;
}

// Newton's method on z(t) - (vertex + sag(r(t))), from the vertex plane; a converged t takes one more
// step, as on the CPU.
bool opticsIntersectAsphere(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double3 position,
                            double3 direction, out double3 hit, out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    if (direction.z == 0.0l) {
        return false;
    }
    const double vertexZ = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceVertexZ);
    double t = opticsMax(kOpticsNewtonMinDistance, (vertexZ - position.z) / direction.z);
    bool converged = false;
    for (int iteration = 0; iteration < kOpticsAsphereIterations; ++iteration) {
        const double3 p = position + opticsScale(direction, t);
        const double r = sqrt(p.x * p.x + p.y * p.y);
        const double residual = p.z - (vertexZ + opticsAsphereSag(lensBuf, lens, surface, r));
        const double radiusRate = r > 1e-12l ? (p.x * direction.x + p.y * direction.y) / r : 0.0l;
        const double rate = direction.z - opticsAsphereSlope(lensBuf, lens, surface, r) * radiusRate;
        const bool close = abs(residual) < kOpticsAsphereTolerance;
        if (abs(rate) < 1e-12l) {
            converged = close;
            break;
        }
        double next = t - residual / rate;
        // Large steps overshoot into the region where the conic is undefined.
        if (abs(next - t) > 10.0l) {
            next = t + (next > t ? 10.0l : -10.0l);
        }
        if (close) {
            converged = true;
            if (next >= kOpticsNewtonMinDistance) {
                t = next;
            }
            break;
        }
        if (next < kOpticsNewtonMinDistance) {
            break;
        }
        t = next;
    }
    if (!converged) {
        const double3 p = position + opticsScale(direction, t);
        converged = abs(p.z - (vertexZ + opticsAsphereSag(lensBuf, lens, surface, sqrt(p.x * p.x + p.y * p.y))))
                    < kOpticsAsphereTolerance;
    }
    if (!converged) {
        converged = opticsIntersectFromBase(lensBuf, lens, surface, true, position, direction, vertexZ, t);
    }
    if (!converged) {
        return false;
    }
    const double3 p = position + opticsScale(direction, t);
    const double r = sqrt(p.x * p.x + p.y * p.y);
    hit = p;
    if (r >= 1e-12l) {
        const double slope = opticsAsphereSlope(lensBuf, lens, surface, r);
        normal = opticsNormalised(double3(-slope * p.x / r, -slope * p.y / r, 1.0l));
    }
    normal = opticsFaceAgainst(direction, normal);
    return true;
}

// Newton's method on z(t) - (vertex + sag(x(t), y(t))), from the vertex plane; a converged t takes
// one more step, as on the CPU.
bool opticsIntersectFreeform(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double3 position,
                             double3 direction, out double3 hit, out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    if (direction.z == 0.0l) {
        return false;
    }
    const double vertexZ = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceVertexZ);
    double t = opticsMax(kOpticsNewtonMinDistance, (vertexZ - position.z) / direction.z);
    bool converged = false;
    for (int iteration = 0; iteration < kOpticsAsphereIterations; ++iteration) {
        const double3 p = position + opticsScale(direction, t);
        const OpticsSagSlope f = opticsFreeformSag(lensBuf, lens, surface, p.x, p.y);
        const double residual = p.z - (vertexZ + f.sag);
        const double rate = direction.z - (f.dx * direction.x + f.dy * direction.y);
        const bool close = abs(residual) < kOpticsAsphereTolerance;
        if (abs(rate) < 1e-12l) {
            converged = close;
            break;
        }
        double next = t - residual / rate;
        // Large steps overshoot into the region where the conic is undefined.
        if (abs(next - t) > 10.0l) {
            next = t + (next > t ? 10.0l : -10.0l);
        }
        if (close) {
            converged = true;
            if (next >= kOpticsNewtonMinDistance) {
                t = next;
            }
            break;
        }
        if (next < kOpticsNewtonMinDistance) {
            break;
        }
        t = next;
    }
    if (!converged) {
        const double3 p = position + opticsScale(direction, t);
        converged = abs(p.z - (vertexZ + opticsFreeformSag(lensBuf, lens, surface, p.x, p.y).sag))
                    < kOpticsAsphereTolerance;
    }
    if (!converged) {
        converged = opticsIntersectFromBase(lensBuf, lens, surface, false, position, direction, vertexZ, t);
    }
    if (!converged) {
        return false;
    }
    const double3 p = position + opticsScale(direction, t);
    const OpticsSagSlope f = opticsFreeformSag(lensBuf, lens, surface, p.x, p.y);
    hit = p;
    normal = opticsFaceAgainst(direction, opticsNormalised(double3(-f.dx, -f.dy, 1.0l)));
    return true;
}

// intersectCylinder(): a biconic that is a circular cylinder, taking the root nearest the vertex plane.
bool opticsIntersectBiconicCylinder(double3 position, double3 direction, double vertexZ, double radius, bool curvedInX,
                                    out double3 hit, out double3 normal)
{
    hit = position;
    normal = double3(0.0l, 0.0l, 1.0l);
    if (direction.z == 0.0l) {
        return false;
    }
    const double toPlane = (vertexZ - position.z) / direction.z;
    const double du = curvedInX ? direction.x : direction.y;
    const double u0 = (curvedInX ? position.x : position.y) + toPlane * du;
    const double a = du * du + direction.z * direction.z;
    const double b = u0 * du - radius * direction.z;
    const double disc = b * b - a * u0 * u0;
    if (!(disc >= 0.0l)) {
        return false;
    }
    const double root = sqrt(disc);
    const double q = b > 0.0l ? -b - root : -b + root;
    const double fromPlane = u0 * u0 / q;
    const double t = toPlane + fromPlane;
    const double z = fromPlane * direction.z;
    if (!(t >= kOpticsNewtonMinDistance) || (z - radius) * radius > 0.0l) {
        return false;
    }
    const double u = u0 + fromPlane * du;
    const double nu = u / radius;
    const double nz = (z - radius) / radius;
    hit = double3(position.x + direction.x * t, position.y + direction.y * t, vertexZ + z);
    normal = opticsFaceAgainst(direction, curvedInX ? double3(nu, 0.0l, nz) : double3(0.0l, nu, nz));
    return true;
}

bool opticsIntersect(StructuredBuffer<double> lensBuf, OpticsLens lens, uint surface, double3 position,
                     double3 direction, out double3 hit, out double3 normal)
{
    const uint kind = uint(opticsSurface(lensBuf, lens, surface, kOpticsSurfaceKind));
    if (kind == kOpticsEvenAsphere || kind == kOpticsOddAsphere) {
        return opticsIntersectAsphere(lensBuf, lens, surface, position, direction, hit, normal);
    }
    if (kind == kOpticsBiconic) {
        const double cx = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvatureX);
        const double cy = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
        if (opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConic) == 0.0l
            && opticsSurface(lensBuf, lens, surface, kOpticsSurfaceConicX) == 0.0l && (cy == 0.0l) != (cx == 0.0l)) {
            const bool curvedInX = cy == 0.0l;
            return opticsIntersectBiconicCylinder(position, direction,
                                                  opticsSurface(lensBuf, lens, surface, kOpticsSurfaceVertexZ),
                                                  1.0l / (curvedInX ? cx : cy), curvedInX, hit, normal);
        }
    }
    if (kind == kOpticsBiconic || kind == kOpticsToroidal) {
        return opticsIntersectFreeform(lensBuf, lens, surface, position, direction, hit, normal);
    }
    if (kind == kOpticsPlane) {
        bool behind = false;
        if (surface > 0) {
            behind = opticsSurface(lensBuf, lens, surface, kOpticsSurfaceVertexZ) < opticsSurface(lensBuf, lens, surface - 1, kOpticsSurfaceVertexZ);
        }
        const bool virtualPlane = behind
            && (opticsSurface(lensBuf, lens, surface, kOpticsSurfaceIsStop) != 0.0l
                || opticsIor(lensBuf, lens, int(surface) - 1, 0) == opticsIor(lensBuf, lens, int(surface), 0));
        return opticsIntersectPlane(position, direction, opticsSurface(lensBuf, lens, surface, kOpticsSurfaceVertexZ),
                                    virtualPlane, hit, normal);
    }
    const double radius = 1.0l / opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCurvature);
    if (kind == kOpticsCylinderX || kind == kOpticsCylinderY) {
        return opticsIntersectCylinder(position, direction,
                                       opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCentreZ), radius,
                                       kind == kOpticsCylinderX ? 0.0l : 1.0l, kind == kOpticsCylinderY ? 0.0l : 1.0l,
                                       hit, normal);
    }
    return opticsIntersectSphere(position, direction, opticsSurface(lensBuf, lens, surface, kOpticsSurfaceCentreZ),
                                 radius, hit, normal);
}

// GLSL refract() for a unit d and n and eta = n1 / n2; false on total internal reflection.
bool opticsRefract(double3 d, double3 n, double eta, out double3 refracted)
{
    refracted = d;
    const double cosi = opticsDot(n, d);
    const double k = 1.0l - eta * eta * (1.0l - cosi * cosi);
    if (k < 0.0l) {
        return false;
    }
    refracted = opticsNormalised(opticsScale(d, eta) - opticsScale(n, eta * cosi + sqrt(k)));
    return true;
}

// The pupil terms: kOpticsTermWords doubles from some offset of a buffer, in these slots; the GPU twin
// of Optics::PupilTerms. The transcendental functions run in single precision, the most Vulkan
// offers; the shift is at most a millimetre or two, so the rounding is far below a pixel.
static const uint kOpticsTermImpression = 0;
static const uint kOpticsTermImpressionPower = 1;
static const uint kOpticsTermComa = 2;
static const uint kOpticsTermAstigmatism = 3;
static const uint kOpticsTermFieldCurvature = 4;
static const uint kOpticsTermZonalRipple = 5;
static const uint kOpticsTermRippleRings = 6;
static const uint kOpticsTermLobes = 7;
static const uint kOpticsTermLobeCount = 8;
static const uint kOpticsTermLobePower = 9;
static const uint kOpticsTermLobeAngle = 10;
static const uint kOpticsTermCaGreenMagenta = 11;
static const uint kOpticsTermCaRedBlue = 12;
static const uint kOpticsTermWords = 13;

// x^e for an integer e up to 64 by squaring in double; any other exponent goes through float pow.
double opticsPupilPow(double x, double e)
{
    if (e >= 0.0l && e <= 64.0l) {
        uint n = uint(e);
        if (double(n) == e) {
            double result = 1.0l;
            double base = x;
            while (n != 0u) {
                if ((n & 1u) != 0u) {
                    result *= base;
                }
                base *= base;
                n >>= 1u;
            }
            return result;
        }
    }
    return double(pow(float(x), float(e)));
}

// cos and sin of n times the angle whose cosine and sine are (c, s), by repeated rotation, for
// an integer n up to 64; false for any other n, which needs the angle itself.
bool opticsPupilMultiple(double n, double c, double s, out double cn, out double sn)
{
    cn = 1.0l;
    sn = 0.0l;
    n = abs(n);
    if (n > 64.0l) {
        return false;
    }
    uint k = uint(n);
    if (double(k) != n) {
        return false;
    }
    for (uint i = 0u; i < k; ++i) {
        const double nc = cn * c - sn * s;
        sn = sn * c + cn * s;
        cn = nc;
    }
    return true;
}

// sin(2 pi t) with the turns folded to a quarter wave first, so the float sine sees at most pi / 2.
double opticsPupilSinTurns(double t)
{
    double f = t - double(int(t));
    if (f > 0.5l) {
        f -= 1.0l;
    } else if (f < -0.5l) {
        f += 1.0l;
    }
    if (f > 0.25l) {
        f = 0.5l - f;
    } else if (f < -0.25l) {
        f = -0.5l - f;
    }
    return double(sin(6.28318530717958647692f * float(f)));
}

// PupilTerms::deltaZAt: the sensor travel for a ray through stop point (stopX, stopY) in stop radii
// from field position (hx, hy) in frame corners; channel is 0 red, 1 green, 2 blue. The angle
// between the two directions is only ever needed as cosines and sines of its multiples, which the
// unit vectors give by rotation, so no double-precision arctangent is needed.
double opticsPupilDeltaZ(StructuredBuffer<double> buf, uint at, double stopX, double stopY, double hx, double hy,
                         uint channel)
{
    const double r = sqrt(stopX * stopX + stopY * stopY);
    const double cx = r > 1e-6l ? stopX / r : 1.0l;
    const double sy = r > 1e-6l ? stopY / r : 0.0l;
    const double h2 = hx * hx + hy * hy;
    const double h = sqrt(h2);
    const bool onAxis = hx == 0.0l && hy == 0.0l;
    const double fx = onAxis ? 1.0l : hx / h;
    const double fy = onAxis ? 0.0l : hy / h;
    const double cosPhi = cx * fx + sy * fy;
    const double sinPhi = sy * fx - cx * fy;
    double dz = 0.0l;
    const double impression = buf[at + kOpticsTermImpression];
    if (impression != 0.0l && r > 0.0l) {
        dz += impression * opticsPupilPow(r, 2.0l * buf[at + kOpticsTermImpressionPower]);
    }
    const double coma = buf[at + kOpticsTermComa];
    if (coma != 0.0l) {
        dz += coma * h * r * cosPhi;
    }
    const double astigmatism = buf[at + kOpticsTermAstigmatism];
    if (astigmatism != 0.0l) {
        dz += astigmatism * h2 * cosPhi * cosPhi;
    }
    const double curvature = buf[at + kOpticsTermFieldCurvature];
    if (curvature != 0.0l) {
        dz += curvature * h2;
    }
    const double ripple = buf[at + kOpticsTermZonalRipple];
    if (ripple != 0.0l) {
        dz += ripple * opticsPupilSinTurns(buf[at + kOpticsTermRippleRings] * r * r);
    }
    const double lobes = buf[at + kOpticsTermLobes];
    if (lobes != 0.0l && r > 0.0l) {
        const double count = buf[at + kOpticsTermLobeCount];
        const double angle = buf[at + kOpticsTermLobeAngle];
        double cn, sn;
        double lobeCos;
        if (opticsPupilMultiple(count, cosPhi, sinPhi, cn, sn)) {
            const float turn = float(count * angle);
            lobeCos = cn * double(cos(turn)) + sn * double(sin(turn));
        } else {
            lobeCos = double(cos(float(count) * (float(atan2(float(sinPhi), float(cosPhi))) - float(angle))));
        }
        dz += lobes * opticsPupilPow(r, buf[at + kOpticsTermLobePower]) * lobeCos;
    }
    if (channel == 1) {
        dz += buf[at + kOpticsTermCaGreenMagenta];
    } else if (channel == 0) {
        dz += 0.5l * buf[at + kOpticsTermCaRedBlue];
    } else {
        dz -= 0.5l * buf[at + kOpticsTermCaRedBlue];
    }
    return dz;
}

// From position along direction (normalised here) through every surface to the image plane.
OpticsTraceResult opticsTraceSequential(StructuredBuffer<double> lensBuf, OpticsLens lens, double3 position,
                                        double3 direction, uint wavelength)
{
    OpticsTraceResult result;
    result.valid = false;
    result.position = position;
    result.direction = direction;
    result.stopX = 0.0l;
    result.stopY = 0.0l;
    result.frontX = 0.0l;
    result.frontY = 0.0l;
    result.blockedLo = 0;
    result.blockedHi = 0;
    double3 pos = position;
    double3 dir = opticsNormalised(direction);
    for (uint i = 0; i < lens.surfaces; ++i) {
        double3 hit;
        double3 normal;
        if (!opticsIntersect(lensBuf, lens, i, pos, dir, hit, normal)) {
            return result;
        }
        pos = hit;
        const double semi = opticsSurface(lensBuf, lens, i, kOpticsSurfaceSemi);
        if (i == 0) {
            const double front = semi > 0.0l ? semi : 1.0l;
            result.frontX = hit.x / front;
            result.frontY = hit.y / front;
        }
        if (opticsSurface(lensBuf, lens, i, kOpticsSurfaceIsStop) != 0.0l) {
            const double h = semi > 0.0l ? semi : 1.0l;
            result.stopX = hit.x / h;
            result.stopY = hit.y / h;
        } else if (semi > 0.0l) {
            const double rrel = sqrt(hit.x * hit.x + hit.y * hit.y) / semi;
            if (rrel > 1.0l && i < 64) {
                if (i < 32) {
                    result.blockedLo |= 1u << i;
                } else {
                    result.blockedHi |= 1u << (i - 32);
                }
            }
        }
        const double n1 = opticsIor(lensBuf, lens, int(i) - 1, wavelength);
        const double n2 = opticsIor(lensBuf, lens, int(i), wavelength);
        if (n1 != n2) {
            double3 refracted;
            if (!opticsRefract(dir, normal, n1 / n2, refracted)) {
                return result;
            }
            dir = refracted;
        }
    }
    double3 image;
    double3 imageNormal;
    if (!opticsIntersectPlane(pos, dir, lens.imagePlaneZ, false, image, imageNormal)) {
        return result;
    }
    result.position = image;
    result.direction = dir;
    result.valid = true;
    return result;
}
