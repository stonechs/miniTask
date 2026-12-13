param(
    [string]$Source = 'resources\minitask-icon-source.png'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$sourcePath = Join-Path $root $Source
$pngPath = Join-Path $root 'resources\minitask-32x32-4bit.png'
$icoPath = Join-Path $root 'resources\minitask.ico'

Add-Type -AssemblyName System.Drawing
$drawingAssembly = [System.Drawing.Bitmap].Assembly.Location
Add-Type -ReferencedAssemblies @('System.dll', $drawingAssembly) -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;

public static class MiniTaskIconBuilder {
    private static readonly Color[] Palette = {
        Color.FromArgb(0, 0, 0, 0),
        Color.FromArgb(255, 7, 16, 37), Color.FromArgb(255, 8, 17, 72),
        Color.FromArgb(255, 24, 34, 92), Color.FromArgb(255, 48, 57, 76),
        Color.FromArgb(255, 74, 83, 98), Color.FromArgb(255, 105, 114, 128),
        Color.FromArgb(255, 143, 151, 164), Color.FromArgb(255, 197, 202, 211),
        Color.FromArgb(255, 0, 93, 37), Color.FromArgb(255, 0, 142, 48),
        Color.FromArgb(255, 0, 190, 57), Color.FromArgb(255, 0, 238, 67),
        Color.FromArgb(255, 177, 38, 0), Color.FromArgb(255, 229, 54, 0),
        Color.FromArgb(255, 255, 139, 0)
    };

    private static int Nearest(Color color) {
        if (color.A < 112) return 0;
        long bestDistance = long.MaxValue;
        int best = 1;
        for (int i = 1; i < Palette.Length; ++i) {
            int dr = color.R - Palette[i].R;
            int dg = color.G - Palette[i].G;
            int db = color.B - Palette[i].B;
            long distance = dr * dr + dg * dg + db * db;
            if (distance < bestDistance) { bestDistance = distance; best = i; }
        }
        return best;
    }

    public static byte[] CreatePng(string sourcePath, string outputPath) {
        using (Bitmap source = new Bitmap(sourcePath))
        using (Bitmap scaled = new Bitmap(32, 32, PixelFormat.Format32bppArgb))
        using (Graphics graphics = Graphics.FromImage(scaled)) {
            graphics.Clear(Color.Transparent);
            graphics.InterpolationMode = System.Drawing.Drawing2D.InterpolationMode.HighQualityBicubic;
            graphics.PixelOffsetMode = System.Drawing.Drawing2D.PixelOffsetMode.HighQuality;
            graphics.DrawImage(source, new Rectangle(0, 0, 32, 32));

            using (Bitmap indexed = new Bitmap(32, 32, PixelFormat.Format4bppIndexed)) {
                ColorPalette palette = indexed.Palette;
                for (int i = 0; i < Palette.Length; ++i) palette.Entries[i] = Palette[i];
                indexed.Palette = palette;

                Rectangle bounds = new Rectangle(0, 0, 32, 32);
                BitmapData data = indexed.LockBits(bounds, ImageLockMode.WriteOnly,
                                                   PixelFormat.Format4bppIndexed);
                try {
                    byte[] packed = new byte[data.Stride * 32];
                    for (int y = 0; y < 32; ++y) {
                        for (int x = 0; x < 32; ++x) {
                            int index = Nearest(scaled.GetPixel(x, y));
                            int offset = y * data.Stride + x / 2;
                            if ((x & 1) == 0) packed[offset] = (byte)(index << 4);
                            else packed[offset] |= (byte)index;
                        }
                    }
                    Marshal.Copy(packed, 0, data.Scan0, packed.Length);
                } finally {
                    indexed.UnlockBits(data);
                }
                indexed.Save(outputPath, ImageFormat.Png);
            }
        }
        byte[] png = File.ReadAllBytes(outputPath);
        if (png.Length < 29 || png[24] != 4 || png[25] != 3)
            throw new InvalidDataException("PNG encoder did not preserve 4-bit indexed color.");
        return png;
    }

    public static void CreateIco(byte[] png, string outputPath) {
        using (FileStream stream = File.Create(outputPath))
        using (BinaryWriter writer = new BinaryWriter(stream)) {
            writer.Write((ushort)0); writer.Write((ushort)1); writer.Write((ushort)1);
            writer.Write((byte)32); writer.Write((byte)32); writer.Write((byte)16);
            writer.Write((byte)0); writer.Write((ushort)1); writer.Write((ushort)4);
            writer.Write((uint)png.Length); writer.Write((uint)22); writer.Write(png);
        }
    }
}
'@

$png = [MiniTaskIconBuilder]::CreatePng($sourcePath, $pngPath)
[MiniTaskIconBuilder]::CreateIco($png, $icoPath)
Get-Item -LiteralPath $pngPath, $icoPath | Select-Object Name, Length
