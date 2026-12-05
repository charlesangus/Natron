# Usd UV Texture

USD Preview texture `UsdUVTexture`, for the preview target.

Generated from the USD Preview shader manifest by `tools/shaders/audit_shader_nodes.py`.

## Outputs

| Name | Type |
| --- | --- |
| rgb | float3 |
| a | float |
| b | float |
| g | float |
| r | float |

## Controls

| Label | Script name | Type | Default | Port | Description |
| --- | --- | --- | --- | --- | --- |
| Bias | `bias` | float4 | 0 0 0 0 | knob only |  |
| Fallback | `fallback` | float4 | 0 0 0 1 | port |  |
| File | `file` | asset |  | can take an image |  |
| Scale | `scale` | float4 | 1 1 1 1 | knob only |  |
| Source Color Space | `sourceColorSpace` | token | auto | knob only | Options: raw, sRGB, auto. |
| St | `st` | float2 | 0 0 | port |  |
| Wrap S | `wrapS` | token | useMetadata | knob only | Options: black, clamp, repeat, mirror, useMetadata. |
| Wrap T | `wrapT` | token | useMetadata | knob only | Options: black, clamp, repeat, mirror, useMetadata. |
