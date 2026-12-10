module RayScene;

// A descriptor would need a binding kind GpuKernel's storage-buffer convention lacks. The address goes
// through two words because the 64-bit form needs shaderInt64, which the device does not enable.
public RaytracingAccelerationStructure sceneAt(uint2 address)
{
    return spirv_asm {
        OpCapability RayQueryKHR;
        OpExtension "SPV_KHR_ray_query";
        result:$$RaytracingAccelerationStructure = OpConvertUToAccelerationStructureKHR $address
    };
}

public bool allFinite(float3 value)
{
    return all(!isinf(value) && !isnan(value));
}

// Ray queries leave non-finite origins and directions, a negative tMin and tMin above tMax undefined, where
// Embree misses or traces from behind the origin.
public bool isTraceable(RayDesc ray)
{
    return allFinite(ray.Origin) && allFinite(ray.Direction) && any(ray.Direction != float3(0.0)) && !isnan(ray.TMax)
        && ray.TMin <= ray.TMax;
}
