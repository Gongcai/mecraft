#version 450 core

#include "gbuffer_contract.glsl"
#include "gpu_material_contract.glsl"

layout(location = 0) out vec4 gAlbedoMaterial;
layout(location = 1) out vec4 gNormalAo;
layout(location = 2) out vec4 gVoxelLight;
layout(location = 3) out vec4 gMaterial;
layout(location = 4) out vec4 gMaterialAux;
layout(location = 5) out vec4 gF0Metallic;
layout(location = 6) out uvec2 gObjectMaterialId;
layout(location = 7) out vec4 gVelocity;

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vTangent;
layout(location = 3) in float vTangentSign;
layout(location = 4) in vec4 vVelocity;
layout(location = 5) flat in uint vObjectId;

layout(binding = 0) uniform sampler2D uBaseColorTexture;
layout(binding = 1) uniform sampler2D uMetallicRoughnessTexture;
layout(binding = 2) uniform sampler2D uNormalTexture;
layout(binding = 3) uniform sampler2D uOcclusionTexture;
layout(binding = 4) uniform sampler2D uEmissiveTexture;
layout(binding = 7) uniform sampler2D uSpecularTexture;
layout(binding = 8) uniform sampler2D uSpecularColorTexture;
layout(binding = 9) uniform sampler2D uClearcoatTexture;
layout(binding = 10) uniform sampler2D uClearcoatRoughnessTexture;
layout(binding = 11) uniform sampler2D uClearcoatNormalTexture;
layout(binding = 12) uniform sampler2D uTransmissionTexture;
layout(binding = 13) uniform sampler2D uThicknessTexture;
layout(std140, binding = 5) uniform GpuMaterialParams {
    GpuMaterial uMaterial;
    uvec4 uMaterialIdentity;
};
layout(std140, binding = 6) uniform StaticMeshFrameParams {
    vec4 uVoxelLight;
    mat4 uViewProj;
    mat4 uPreviousViewProj;
    vec4 uCameraPosition;
    vec4 uSunDirection;
    vec4 uSunColor;
    vec4 uAmbientColor;
    vec4 uFogColor;
    vec4 uFogParams;
};

#include "static_mesh_material.glsl"

void main() {
    MaterialSample sampledMaterial = sampleStaticMeshMaterial(vUv);
    vec4 baseColor = sampledMaterial.baseColor;
    if (!materialPassesAlphaTest(uMaterial, baseColor.a)) {
        discard;
    }

    vec3 geometricNormal = normalize(vNormal);
    vec3 tangent = normalize(vTangent - geometricNormal * dot(vTangent, geometricNormal));
    vec3 bitangent = normalize(cross(geometricNormal, tangent)) * vTangentSign;
    vec3 tangentNormal = decodeMaterialTangentNormal(
        texture(uNormalTexture, vUv).xyz,
        uMaterial.materialFactors.z);
    vec3 worldNormal = normalize(mat3(tangent, bitangent, geometricNormal) * normalize(tangentNormal));

    float roughness = sampledMaterial.perceptualRoughness;
    float metalness = sampledMaterial.metalness;
    float occlusion = sampledMaterial.occlusion;
    vec3 emissive = evaluateMaterialEmission(sampledMaterial);
    float emissiveStrength = max(max(emissive.r, emissive.g), emissive.b);

    SurfaceMaterialAux aux = defaultSurfaceMaterialAux();
    aux.materialKind = float(MATERIAL_STATIC_MESH);
    aux.metalness = metalness;

    SurfaceMaterial material = defaultSurfaceMaterial();
    material.perceptualRoughness = roughness;
    material.specularF90 = sampledMaterial.specularF90;
    material.emission = emissiveStrength;

    gAlbedoMaterial = vec4(baseColor.rgb, emissiveStrength);
    gNormalAo = packGBufferNormalAo(worldNormal, occlusion);
    gVoxelLight = vec4(clamp(uVoxelLight.xy, 0.0, 1.0), 0.0, 1.0);
    gMaterial = packGBufferMaterial(material);
    gMaterialAux = packGBufferMaterialAux(aux);
    gF0Metallic = packGBufferF0Metallic(
        pbrMaterialSpecularF0(
            sampledMaterial.dielectricF0, baseColor.rgb, metalness),
        metalness);
    gObjectMaterialId = uvec2(vObjectId, uMaterialIdentity.x);
    gVelocity = packGBufferPerObjectVelocity(vVelocity.xy, vVelocity.z, vVelocity.w);
}
