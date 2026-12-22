using System.Collections.Generic;
using UnityEngine;

/// <summary>
/// The scour's sculpted body: stitched head, ribs, arms and all, as a set of meshes that ShadowEntity hangs on
/// its joints. They're baked into Resources/ScourBody.bytes by Tools/ScourSculpt/bake.py (which describes the
/// file), loaded once, and shared by every scour. Each part has a detailed mesh and a light one for far off.
/// </summary>
public static class ScourBody
{
    public class Part
    {
        /// <summary>Where its joint is, from its parent's (for a 2.4m figure).</summary>
        public Vector3 pivot;
        /// <summary>Which way it's turned at rest.</summary>
        public Quaternion rest;
        public Mesh near, far;
    }

    static Dictionary<string, Part> parts;
    static Material skin;

    /// <summary>Clears this class's static state (StaticReset calls it when Play starts).</summary>
    internal static void ResetStatics()
    {
        if (parts != null)
        {
            foreach (var part in parts.Values)
            {
                StaticReset.Drop(ref part.near);
                StaticReset.Drop(ref part.far);
            }
        }
        parts = null;
        if (skin != null) Object.DestroyImmediate(skin.mainTexture);
        StaticReset.Drop(ref skin);
    }

    public static Part Get(string name)
    {
        if (parts == null) Load();
        return parts[name];
    }

    static void Load()
    {
        var file = Resources.Load<TextAsset>("ScourBody");
        if (file == null) throw new System.IO.FileNotFoundException("Resources/ScourBody.bytes is missing (Tools/ScourSculpt/bake.py makes it).");
        var loaded = new Dictionary<string, Part>();
        using (var data = new System.IO.BinaryReader(new System.IO.MemoryStream(file.bytes)))
        {
            int count = data.ReadInt32();
            for (int i = 0; i < count; i++)
            {
                string name = System.Text.Encoding.ASCII.GetString(data.ReadBytes(data.ReadByte()));
                loaded[name] = new Part
                {
                    pivot = ReadVector(data),
                    rest = Quaternion.LookRotation(ReadVector(data)),
                    near = ReadMesh(data, "Scour " + name),
                    far = ReadMesh(data, "Scour " + name + " Far"),
                };
            }
        }
        Resources.UnloadAsset(file);
        parts = loaded;
    }

    static Vector3 ReadVector(System.IO.BinaryReader data)
    {
        float x = data.ReadSingle(), y = data.ReadSingle(), z = data.ReadSingle();
        return new Vector3(x, y, z);
    }

    static Mesh ReadMesh(System.IO.BinaryReader data, string name)
    {
        var verts = new Vector3[data.ReadInt32()];
        var normals = new Vector3[verts.Length];
        var uvs = new Vector2[verts.Length];
        var tris = new int[data.ReadInt32()];
        Vector3 min = ReadVector(data), size = ReadVector(data) / 65535f;
        for (int i = 0; i < verts.Length; i++)
        {
            float x = data.ReadUInt16(), y = data.ReadUInt16(), z = data.ReadUInt16();
            verts[i] = min + Vector3.Scale(new Vector3(x, y, z), size);
            float nx = data.ReadSByte(), ny = data.ReadSByte(), nz = data.ReadSByte();
            normals[i] = new Vector3(nx, ny, nz).normalized;
            float u = data.ReadByte(), v = data.ReadByte();
            uvs[i] = new Vector2(u, v) / 255f;
            data.ReadByte(); // (padding)
        }
        for (int i = 0; i < tris.Length; i++) tris[i] = data.ReadUInt16();

        var mesh = new Mesh { name = name };
        mesh.SetVertices(verts);
        mesh.SetNormals(normals);
        mesh.SetUVs(0, uvs);
        mesh.SetTriangles(tris, 0);
        mesh.UploadMeshData(true);
        return mesh;
    }

    // What it's made of, as linear colours: the darkest and palest of its mottling.
    static readonly Color[] Dark =
    {
        new Color(0.012f, 0.011f, 0.014f), // skin
        new Color(0.012f, 0.011f, 0.013f), // tar
        new Color(0.035f, 0.006f, 0.008f), // flesh
        new Color(0.13f, 0.09f, 0.06f),    // bone
    };
    static readonly Color[] Pale =
    {
        new Color(0.060f, 0.054f, 0.056f),
        new Color(0.012f, 0.011f, 0.013f),
        new Color(0.17f, 0.022f, 0.018f),
        new Color(0.27f, 0.22f, 0.155f),
    };

    /// <summary>
    /// Wet black skin, lit by the flashlight. One material for all of it: the meshes' UVs pick the stuff and its
    /// mottling (across) and how deep in a crease it is (up) out of a small texture.
    /// </summary>
    public static Material Skin
    {
        get
        {
            if (skin != null) return skin;
            const int column = 64, height = 64;
            var texture = new Texture2D(column * Dark.Length, height, TextureFormat.RGBA32, false) { name = "Scour Skin", wrapMode = TextureWrapMode.Clamp };
            var pixels = new Color[texture.width * height];
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < texture.width; x++)
                {
                    float mottle = Mathf.InverseLerp(0.06f, 0.94f, (x % column + 0.5f) / column);
                    Color c = Color.Lerp(Dark[x / column], Pale[x / column], mottle) * (y / (height - 1f));
                    c.a = 1f;
                    pixels[y * texture.width + x] = c.gamma;
                }
            }
            texture.SetPixels(pixels);
            texture.Apply(false, true);
            skin = MaterialFactory.LitTextured(texture, null, 0.58f);
            skin.name = "Scour Skin";
            return skin;
        }
    }
}
