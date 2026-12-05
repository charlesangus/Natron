# Usd Preview Surface

USD Preview surface `UsdPreviewSurface`, for the preview target.

Generated from the USD Preview shader manifest by `tools/shaders/audit_shader_nodes.py`.

## Outputs

| Name | Type |
| --- | --- |
| surface | terminal |
| displacement | terminal |

## Controls

| Label | Script name | Type | Default | Port | Description |
| --- | --- | --- | --- | --- | --- |
| Clearcoat | `clearcoat` | float | 0 | port |  |
| Clearcoat Roughness | `clearcoatRoughness` | float | 0.01 | port |  |
| Diffuse Color | `diffuseColor` | color3f | 0.18 0.18 0.18 | port |  |
| Displacement | `displacement` | float | 0 | port |  |
| Emissive Color | `emissiveColor` | color3f | 0 0 0 | port |  |
| IOR | `ior` | float | 1.5 | port |  |
| Metallic | `metallic` | float | 0 | port |  |
| Normal | `normal` | normal3f | 0 0 1 | port |  |
| Occlusion | `occlusion` | float | 1 | port |  |
| Opacity | `opacity` | float | 1 | port |  |
| Opacity Mode | `opacityMode` | token | transparent | knob only | Options: transparent, presence. |
| Opacity Threshold | `opacityThreshold` | float | 0 | knob only |  |
| Roughness | `roughness` | float | 0.5 | port |  |
| Specular Color | `specularColor` | color3f | 0 0 0 | port |  |
| Use Specular Workflow | `useSpecularWorkflow` | int | 0 | knob only |  |
