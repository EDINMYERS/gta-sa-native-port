// The pictures and the letters of the launcher come from the player's own disc: MODELS\TXD\LOADSCS.TXD (the loading screens) and
// MODELS\FONTS.TXD (the two alphabets). This reads the textures of a PS2 .TXD file. Launcher.ps1 compiles it; nothing of the game is in here.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public sealed class DiscTexture {
    public string Name;
    public int Width, Height;
    public byte[] Bgra; // 4 bytes for each pixel, from the top left

    // Every texture of the file, in the order of the file. A file that is not what it should be gives an empty list.
    public static List<DiscTexture> Read(string path) {
        var found = new List<DiscTexture>();
        try {
            byte[] d = File.ReadAllBytes(path);
            if (d.Length < 28 || Int(d, 0) != 0x16) return found;
            int at = 12 + 12 + Int(d, 16); // the dictionary, and its first part: how many textures there are
            while (at + 12 <= d.Length && Int(d, at) == 0x15) {
                int next = at + 12 + Int(d, at + 4);
                DiscTexture t = One(d, at + 12, Math.Min(next, d.Length));
                if (t != null) found.Add(t);
                at = next;
            }
        } catch (IOException) { } catch (UnauthorizedAccessException) { } catch (IndexOutOfRangeException) { } catch (ArgumentException) { }
        return found;
    }

    static int Int(byte[] d, int at) { return BitConverter.ToInt32(d, at); }

    // One texture: "PS2", its name, its mask, then the size, the pixels and the palette, each pixel block behind a header of 0x50 bytes.
    static DiscTexture One(byte[] d, int at, int end) {
        at += 12 + Int(d, at + 4);                     // "PS2" and the filter
        string name = Text(d, at + 12, Int(d, at + 4)); at += 12 + Int(d, at + 4);
        at += 12 + Int(d, at + 4);                     // the name of the mask
        at += 12;                                      // the rest is one block:
        int head = at + 12; at = head + Int(d, at + 4); // the size and kind
        int w = Int(d, head), h = Int(d, head + 4), depth = Int(d, head + 8), kind = Int(d, head + 12);
        int pixelBytes = Int(d, head + 48), paletteBytes = Int(d, head + 52);
        if ((depth != 4 && depth != 8) || w < 8 || h < 8 || w > 1024 || h > 1024) return null;
        bool headers = (kind & 0x20000) != 0;          // then the pixels lie as the graphics chip wants them, and each block has a header
        int pixels = at + 12 + (headers ? 0x50 : 0), colours = at + 12 + pixelBytes + (headers ? 0x50 : 0);
        if (colours + (depth == 8 ? 1024 : 64) > end || pixels + w * h * depth / 8 > end) return null;

        var t = new DiscTexture { Name = name, Width = w, Height = h, Bgra = new byte[w * h * 4] };
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            int i = headers ? Swizzled(d, pixels, w, x, y, depth) : depth == 8 ? d[pixels + y * w + x] : (d[pixels + (y * w + x) / 2] >> ((x & 1) * 4)) & 15;
            if (depth == 8) i = (i & 0xE7) | (i & 8) << 1 | (i & 16) >> 1; // the palette of 256 colours lies in blocks of 8
            int c = colours + i * 4, o = (y * w + x) * 4;
            t.Bgra[o] = d[c + 2]; t.Bgra[o + 1] = d[c + 1]; t.Bgra[o + 2] = d[c];
            t.Bgra[o + 3] = (byte)Math.Min(255, d[c + 3] * 255 / 128);     // 128 is opaque on the PS2
        }
        return t;
    }

    static string Text(byte[] d, int at, int length) {
        int n = 0; while (n < length && d[at + n] != 0) n++;
        return Encoding.ASCII.GetString(d, at, n);
    }

    // The game sends its textures to the graphics chip as if they were 32 bit pictures of a smaller size: every byte lies where the chip needs it.
    static int Swizzled(byte[] d, int start, int w, int x, int y, int depth) {
        if (depth == 8) {
            int block = (y & ~15) * w + (x & ~15) * 2, swap = (((y + 2) >> 2) & 1) * 4;
            int row = (((y & ~3) >> 1) + (y & 1)) & 7, column = row * w * 2 + ((x + swap) & 7) * 4, part = ((y >> 1) & 1) + ((x >> 2) & 2);
            return d[start + block + column + part];
        }
        return Four(d, start, w, x, y);
    }

    // 4 bits: read as PSMT4, sent as a PSMCT16 picture of half the width and height. A page holds 32 blocks, a block 4 columns.
    static readonly int[] Blocks = { 0, 2, 8, 10, 1, 3, 9, 11, 4, 6, 12, 14, 5, 7, 13, 15, 16, 18, 24, 26, 17, 19, 25, 27, 20, 22, 28, 30, 21, 23, 29, 31 };
    static readonly int[] Sent = { 0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27 }, Seen = { 0, 8, 32, 40, 64, 72, 96, 104 };
    static int[] sentAt; // halfword of a page -> x + y * 64 in the picture that was sent
    static int Four(byte[] d, int start, int w, int x, int y) {
        if (sentAt == null) {
            var p = new int[4096];
            for (int py = 0; py < 64; py++) for (int px = 0; px < 64; px++)
                p[Blocks[(py >> 3) * 4 + (px >> 4)] * 128 + ((py & 7) >> 1) * 32 + (py & 1) * 4 + Sent[px & 15]] = px + py * 64;
            sentAt = p;
        }
        int column = (y & 15) >> 2, lower = (y & 3) >> 1, turn = (column & 1) != lower ? 4 : 0;
        int nibble = column * 128 + (y & 1) * 16 + lower + Seen[(x & 7) ^ turn] + ((x >> 3) & 3) * 2; // in its block
        int at = sentAt[Blocks[((y & 127) >> 4) * 4 + ((x & 127) >> 5)] * 128 + (nibble >> 2)];
        int b = d[start + (((at >> 6) + (y >> 7) * 64) * (w >> 1) + (at & 63) + (x >> 7) * 64) * 2 + ((nibble >> 1) & 1)];
        return (nibble & 1) != 0 ? b >> 4 : b & 15;
    }
}

// Words in the letters of the game. font1 holds the block letters of the GTA logo (from its row 9 on), font2 the Gothic ones of the places.
public sealed class DiscFont {
    const int CellW = 32, CellH = 40, Fine = 3;        // a letter is 32 x 40 pixels; it is drawn three times as large, with sharp edges
    readonly byte[] sheet; readonly int width; readonly bool blocks;
    const string BlockLetters = "0123456789:abcdefghijklmnopqrstuvwxyz\u00e0\u00e1\u00e2\u00e4\u00e6\u00e7\u00e8\u00e9\u00ea\u00eb\u00ec\u00ed\u00ee\u00ef\u00f2\u00f3\u00f4\u00f6\u00f9\u00fa\u00fb\u00fc\u00df\u00f1\u00bf'.";

    public DiscFont(DiscTexture t, bool gtaBlocks) {
        blocks = gtaBlocks; width = t.Width; sheet = new byte[t.Width * t.Height];
        for (int i = 0; i < sheet.Length; i++) sheet[i] = t.Bgra[i * 4 + 3];
    }
    int Cell(char c) {
        if (!blocks) return c > ' ' && c < 127 ? c - 32 : -1;
        int i = BlockLetters.IndexOf(char.ToLowerInvariant(c));
        return i < 0 ? -1 : 9 * 16 + i;
    }
    int Alpha(int cell, int x, int y) {
        if (x < 0 || y < 0 || x >= CellW || y >= CellH) return 0;
        int at = ((cell >> 4) * CellH + y) * width + (cell & 15) * CellW + x;
        return at < sheet.Length ? sheet[at] : 0;
    }
    // The word as a picture: colour 0xRRGGBB with a black edge of "edge" fine pixels. size gets its width and height.
    public byte[] Line(string text, int colour, int edge, int[] size) {
        var cells = new List<int[]>(); int w = 0;     // cell, first column, where it stands
        foreach (char c in text) {
            int cell = Cell(c), first = CellW, last = -1;
            if (cell >= 0) for (int x = 0; x < CellW; x++) for (int y = 0; y < CellH; y++) if (Alpha(cell, x, y) > 60) { if (x < first) first = x; last = x; }
            if (last < 0) { w += 10; continue; }
            cells.Add(new[] { cell, first, w, last - first + 1 }); w += last - first + 1 + (blocks ? 1 : 2);
        }
        int wide = (w + 2) * Fine + 2 * edge, high = CellH * Fine + 2 * edge;
        var ink = new float[wide * high];
        foreach (int[] g in cells) for (int y = 0; y < CellH * Fine; y++) for (int x = -Fine; x < (g[3] + 1) * Fine; x++) {
            float sx = (x + 0.5f) / Fine - 0.5f, sy = (y + 0.5f) / Fine - 0.5f; int ix = (int)Math.Floor(sx), iy = (int)Math.Floor(sy); float fx = sx - ix, fy = sy - iy;
            float a = (Alpha(g[0], g[1] + ix, iy) * (1 - fx) + Alpha(g[0], g[1] + ix + 1, iy) * fx) * (1 - fy) + (Alpha(g[0], g[1] + ix, iy + 1) * (1 - fx) + Alpha(g[0], g[1] + ix + 1, iy + 1) * fx) * fy;
            a = Math.Max(0, Math.Min(1, (a / 255 - 0.5f) * 2.6f + 0.5f));
            int at = (y + edge) * wide + g[2] * Fine + x + edge;
            if (at >= 0 && at < ink.Length && a > ink[at]) ink[at] = a;
        }
        var reach = new List<int[]>();
        for (int y = -edge; y <= edge; y++) for (int x = -edge; x <= edge; x++) if (x * x + y * y <= edge * edge) reach.Add(new[] { x, y });
        var p = new byte[wide * high * 4];
        for (int y = 0; y < high; y++) for (int x = 0; x < wide; x++) {
            float a = ink[y * wide + x], around = a;
            if (around < 1) foreach (int[] r in reach) { int nx = x + r[0], ny = y + r[1]; if (nx >= 0 && ny >= 0 && nx < wide && ny < high && ink[ny * wide + nx] > around) around = ink[ny * wide + nx]; }
            if (around <= 0) continue;
            int o = (y * wide + x) * 4;
            for (int k = 0; k < 3; k++) p[o + k] = (byte)(((colour >> (8 * k)) & 255) * a / around);
            p[o + 3] = (byte)(255 * around);
        }
        size[0] = wide; size[1] = high;
        return p;
    }
}

// So that the task bar shows the window with its own picture and not as "Windows PowerShell".
public static class DiscTaskBar {
    [System.Runtime.InteropServices.DllImport("shell32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    static extern int SetCurrentProcessExplicitAppUserModelID(string id);
    public static void Own(string id) { SetCurrentProcessExplicitAppUserModelID(id); }
}
