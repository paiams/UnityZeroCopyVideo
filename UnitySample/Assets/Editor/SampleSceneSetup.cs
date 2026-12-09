using System;
using System.Linq;
using UnityEditor;
using UnityEditor.SceneManagement;
using UnityEngine;
using UnityEngine.Rendering;

namespace UnityZeroCopyVideo.Sample.Editor
{
    public static class SampleSceneSetup
    {
        private const string ScenePath = "Assets/Scenes/MultiStreamSample.unity";

        [MenuItem("UnityZeroCopyVideo/Setup Multi-Stream Sample Scene")]
        public static void BuildSampleScene()
        {
            if (!Application.isBatchMode && !EditorSceneManager.SaveCurrentModifiedScenesIfUserWantsTo())
                return;

            var shader = Shader.Find("UnityZeroCopyVideo/UnlitNV12");
            if (!shader)
                throw new InvalidOperationException("Install the Unity Zero-Copy Video package before building the sample.");

            var target = BuildTarget.StandaloneWindows64;
            PlayerSettings.SetUseDefaultGraphicsAPIs(target, false);
            PlayerSettings.SetGraphicsAPIs(target, new[] { GraphicsDeviceType.Direct3D12, GraphicsDeviceType.Direct3D11 });
            if (!AssetDatabase.IsValidFolder("Assets/Materials"))
                AssetDatabase.CreateFolder("Assets", "Materials");
            if (!AssetDatabase.IsValidFolder("Assets/Scenes"))
                AssetDatabase.CreateFolder("Assets", "Scenes");

            var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
            var camera = new GameObject("Main Camera").AddComponent<Camera>();
            camera.tag = "MainCamera";
            camera.transform.position = new Vector3(0, 0, -6.5f);
            camera.clearFlags = CameraClearFlags.SolidColor;
            camera.backgroundColor = new Color(0.06f, 0.07f, 0.09f);
            camera.orthographic = true;
            camera.orthographicSize = 3.35f;

            var controller = new GameObject("SampleController").AddComponent<MultiStreamSampleController>();
            controller.streams = new[]
            {
                CreateSlot(shader, "Stream_H264_NV12", "H.264 NV12", "sample_h264_nv12.h264", -3.3f, UzcvCodec.H264, UzcvOutputFormat.NV12),
                CreateSlot(shader, "Stream_HEVC_NV12", "HEVC NV12", "sample_hevc_nv12.h265", -1.1f, UzcvCodec.HEVC, UzcvOutputFormat.NV12),
                CreateSlot(shader, "Stream_H264_RGBA", "H.264 RGBA", "sample_h264_rgba.h264", 1.1f, UzcvCodec.H264, UzcvOutputFormat.RGBA),
                CreateSlot(shader, "Stream_MP4_URL", "MP4 URL", "sample_video.mp4", 3.3f, UzcvCodec.Auto, UzcvOutputFormat.NV12, useUrlInput: true)
            };

            if (!EditorSceneManager.SaveScene(scene, ScenePath))
                throw new InvalidOperationException($"Could not save {ScenePath}.");

            EditorBuildSettings.scenes = new[] { new EditorBuildSettingsScene(ScenePath, true) }
                .Concat(EditorBuildSettings.scenes.Where(item => item.path != ScenePath))
                .ToArray();
            AssetDatabase.SaveAssets();
            Debug.Log($"[UZCV Sample] Generated {ScenePath} and configured Direct3D12 with Direct3D11 fallback.");
        }

        private static MultiStreamSampleController.StreamSlot CreateSlot(
            Shader shader, string name, string label, string file, float x, UzcvCodec codec, UzcvOutputFormat format,
            bool useUrlInput = false)
        {
            bool nv12 = format == UzcvOutputFormat.NV12;
            string path = $"Assets/Materials/{name}.mat";
            var material = AssetDatabase.LoadAssetAtPath<Material>(path);
            if (!material)
            {
                material = new Material(shader);
                AssetDatabase.CreateAsset(material, path);
            }
            else
            {
                material.shader = shader;
            }
            material.SetFloat("_UseNV12", nv12 ? 1f : 0f);
            if (nv12)
                material.EnableKeyword("USE_NV12");
            else
                material.DisableKeyword("USE_NV12");
            EditorUtility.SetDirty(material);

            var quad = GameObject.CreatePrimitive(PrimitiveType.Quad);
            quad.name = name;
            quad.transform.position = new Vector3(x, -1.2f, 0);
            quad.transform.localScale = new Vector3(1.9f, 1.9f, 1);
            UnityEngine.Object.DestroyImmediate(quad.GetComponent<Collider>());
            var player = quad.AddComponent<ZeroCopyVideoPlayer>();
            player.Codec = codec;
            player.OutputFormat = format;
            player.EnableZeroCopy = nv12;
            player.TargetRenderer = quad.GetComponent<Renderer>();
            player.TargetRenderer.sharedMaterial = material;

            return new MultiStreamSampleController.StreamSlot
            {
                label = label,
                player = player,
                streamingAssetsFile = file,
                codec = codec,
                useUrlInput = useUrlInput
            };
        }
    }
}
