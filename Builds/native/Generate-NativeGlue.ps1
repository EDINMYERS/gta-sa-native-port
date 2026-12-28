# Generates the glue that joins the main recompile and the 8 overlay recompiles into one build:
#   generated\include\ps2_recompiled_functions.h  (main header + all overlay declarations)
#   generated\include\ps2_recompiled_stubs.h       (main stub header)
#   generated\overlay_tables.cpp                   (one {pc, fn} table per overlay)
#   generated\gta_sa_override.cpp                  (game override: overlay window + table registration)
# Only reads the Recompiled\ folders; writes only under Builds\native\generated.
param(
    [string]$Main = (Join-Path $PSScriptRoot '..\..\Recompiled\main-ovl-stubs_2026-11-28'),
    [string]$OvlRoot = (Join-Path $PSScriptRoot '..\..\Recompiled\overlays-v2_2026-11-28'),
    [string]$MainX = (Join-Path $PSScriptRoot '..\..\Recompiled\mainx_2026-11-28'),
    [string]$Out = (Join-Path $PSScriptRoot 'generated')
)
$ErrorActionPreference = 'Stop'
$overlays = [ordered]@{ MPEG = 1; CREDITS = 2; INIT = 3; CLOTHES = 4; JPEG = 5; FILELOAD = 6; MC = 7; CUTSCENE = 8 }
New-Item -ItemType Directory -Force -Path (Join-Path $Out 'include') | Out-Null

# 1) function header = MAIN header only. Overlay sources are compiled with their own
#    overlay header force-included (see CMakeLists.txt), so overlay changes never touch
#    this header (and never invalidate the precompiled header of the main build).
#    Files are only rewritten when their content changes, to keep incremental builds incremental.
function Write-IfChanged([string]$Path, [string]$Text) {
    if ((Test-Path -LiteralPath $Path) -and ([IO.File]::ReadAllText($Path) -ceq $Text)) { return }
    [IO.File]::WriteAllText($Path, $Text)
}
$sw = [Diagnostics.Stopwatch]::StartNew()

# Chunk aliases (see Analysis\chunked-functions-perf_2026-11-29.md, option 1).
# Ghidra "chunk" rows (entry_/caseD_/default_/switchD_, optionally OVL_<X>_-prefixed) that start
# inside a real function are registered in the function table before the owner's resume pcs
# (first wins), so resumes land in the chunk and every block exit becomes a scheduler round trip.
# For every table pc whose current entry is a chunk AND whose containing owner has
# `case 0x<pc>u: goto label_<pc>;` in its generated top-of-function resume switch, the owner
# is used instead (same code from the same label; internal branches stay gotos).
# Pcs claimed by more than one containing owner are skipped (ambiguous).
if (-not ('GtaSaChunkAliasScanner' -as [type])) {
    Add-Type -Language CSharp -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Collections.Concurrent;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;

public sealed class GtaSaChunkAliasResult
{
    public SortedDictionary<uint, string> Aliases = new SortedDictionary<uint, string>();
    public int Owners, OwnerCases, TableChunks, ChunkNoOwnerCase, ChunkAmbiguous, OwnerUndeclared;
}

public static class GtaSaChunkAliasScanner
{
    static readonly Regex ChunkRx = new Regex(@"^(OVL_[A-Za-z0-9]+_)?(entry_|caseD_|default_|switchD_)", RegexOptions.Compiled | RegexOptions.CultureInvariant);
    static readonly Regex AddrRx = new Regex(@"^// Address: 0x([0-9a-f]+) - 0x([0-9a-f]+)\s*$", RegexOptions.Compiled | RegexOptions.CultureInvariant);
    static readonly Regex CaseRx = new Regex(@"^\s*case 0x([0-9a-f]+)u: goto label_([0-9a-f]+);\s*$", RegexOptions.Compiled | RegexOptions.CultureInvariant);
    static readonly Regex RegRx = new Regex(@"\] = ([A-Za-z0-9_]+); // 0x([0-9a-f]+)$", RegexOptions.Compiled | RegexOptions.CultureInvariant);
    static readonly Regex DeclRx = new Regex(@"^void ([A-Za-z0-9_]+)\(uint8_t\* rdram", RegexOptions.Compiled | RegexOptions.CultureInvariant);

    public static bool IsChunk(string fn) { return ChunkRx.IsMatch(fn); }

    sealed class Owner { public string Fn; public uint Start, End; public List<uint> Cases = new List<uint>(); }

    // The real functions of one generated file: <fn>.cpp with one function, or batch_<address>.cpp with many (batch_guest_kb).
    static List<Owner> ScanFile(string path)
    {
        string only = Path.GetFileNameWithoutExtension(path);
        bool batch = only.StartsWith("batch_", StringComparison.Ordinal);
        var found = new List<Owner>();
        Owner o = null;              // the function being read; null = skip to the next one
        bool gotAddr = false, inSwitch = false;
        using (var sr = new StreamReader(path, Encoding.UTF8, false, 1 << 16))
        {
            string line;
            while ((line = sr.ReadLine()) != null)
            {
                if (line.StartsWith("// Function: ", StringComparison.Ordinal))
                {
                    o = new Owner(); gotAddr = false; inSwitch = false;
                    continue;
                }
                if (o == null) { if (!batch) break; continue; }
                if (!gotAddr)
                {
                    var m = AddrRx.Match(line);
                    if (m.Success) { o.Start = Convert.ToUInt32(m.Groups[1].Value, 16); o.End = Convert.ToUInt32(m.Groups[2].Value, 16); gotAddr = true; }
                    continue;
                }
                if (o.Fn == null)
                {
                    if (line.StartsWith("void ", StringComparison.Ordinal))
                    {
                        int p = line.IndexOf('(');
                        o.Fn = p > 5 ? line.Substring(5, p - 5) : "";
                        if (batch ? IsChunk(o.Fn) : o.Fn != only) { o = null; continue; }
                        if (o.End > o.Start) found.Add(o);
                    }
                    continue;
                }
                string t = line.Trim();
                if (!inSwitch)
                {
                    if (t == "switch (ctx->pc) {") inSwitch = true;
                    else if (t.StartsWith("ctx->pc =", StringComparison.Ordinal)) o = null;
                    continue;
                }
                if (t.StartsWith("default:", StringComparison.Ordinal) || t == "}") { o = null; continue; }
                var cm = CaseRx.Match(line);
                if (cm.Success && cm.Groups[1].Value == cm.Groups[2].Value) o.Cases.Add(Convert.ToUInt32(cm.Groups[1].Value, 16));
            }
        }
        return found;
    }

    public static HashSet<string> ReadDeclarations(string header)
    {
        var set = new HashSet<string>(StringComparer.Ordinal);
        foreach (var line in File.ReadLines(header))
        {
            var m = DeclRx.Match(line);
            if (m.Success) set.Add(m.Groups[1].Value);
        }
        return set;
    }

    // genDir: folder with one <fn>.cpp per recompiled function, or batch_<address>.cpp files with many, plus register_functions.cpp.
    // declared: optional set of owner symbols that may be referenced (null = no check).
    public static GtaSaChunkAliasResult Build(string genDir, HashSet<string> declared)
    {
        var r = new GtaSaChunkAliasResult();
        var files = new List<string>();
        foreach (var f in Directory.EnumerateFiles(genDir, "*.cpp", SearchOption.TopDirectoryOnly))
        {
            string fn = Path.GetFileNameWithoutExtension(f);
            if (!fn.StartsWith("batch_", StringComparison.Ordinal) && (fn == "register_functions" || IsChunk(fn) || fn.IndexOf("_0x", StringComparison.Ordinal) < 0)) continue;
            files.Add(f);
        }
        var bag = new ConcurrentBag<Owner>();
        Parallel.ForEach(files, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, f =>
        {
            foreach (var o in ScanFile(f)) bag.Add(o);
        });
        var owners = new List<Owner>(bag);
        owners.Sort((a, b) => a.Start != b.Start ? a.Start.CompareTo(b.Start) : string.CompareOrdinal(a.Fn, b.Fn));
        r.Owners = owners.Count;

        var caseOwner = new Dictionary<uint, string>();
        var ambiguous = new HashSet<uint>();
        foreach (var o in owners)
        {
            if (declared != null && !declared.Contains(o.Fn)) { r.OwnerUndeclared++; continue; }
            foreach (var c in o.Cases)
            {
                if (c <= o.Start || c >= o.End) continue;
                r.OwnerCases++;
                string prev;
                if (caseOwner.TryGetValue(c, out prev)) { if (prev != o.Fn) ambiguous.Add(c); }
                else caseOwner[c] = o.Fn;
            }
        }

        // Current (first-wins) table entry per pc, as emitted by the recompiler.
        var current = new Dictionary<uint, string>();
        foreach (var line in File.ReadLines(Path.Combine(genDir, "register_functions.cpp")))
        {
            if (line.IndexOf("] = ", StringComparison.Ordinal) < 0) continue;
            var m = RegRx.Match(line);
            if (!m.Success) continue;
            uint pc = Convert.ToUInt32(m.Groups[2].Value, 16);
            if (!current.ContainsKey(pc)) current[pc] = m.Groups[1].Value;
        }
        foreach (var kv in current)
        {
            if (!IsChunk(kv.Value)) continue;
            r.TableChunks++;
            string owner;
            if (ambiguous.Contains(kv.Key)) { r.ChunkAmbiguous++; continue; }
            if (!caseOwner.TryGetValue(kv.Key, out owner)) { r.ChunkNoOwnerCase++; continue; }
            r.Aliases[kv.Key] = owner;
        }
        return r;
    }
}
'@
}
function Format-AliasStats([string]$Label, $R) {
    "  chunk aliases {0,-9} aliased={1} tableChunks={2} noOwnerCase={3} ambiguous={4} owners={5} ownerUndeclared={6}" -f $Label, $R.Aliases.Count, $R.TableChunks, $R.ChunkNoOwnerCase, $R.ChunkAmbiguous, $R.Owners, $R.OwnerUndeclared
}

Write-IfChanged (Join-Path $Out 'include\ps2_recompiled_functions.h') ([IO.File]::ReadAllText((Join-Path $Main 'ps2_recompiled_functions.h')))
Write-IfChanged (Join-Path $Out 'include\ps2_recompiled_stubs.h') ([IO.File]::ReadAllText((Join-Path $Main 'ps2_recompiled_stubs.h')))

# 2) overlay tables
$t = New-Object Text.StringBuilder
[void]$t.AppendLine('// AUTO-GENERATED by Generate-NativeGlue.ps1 - overlay function tables')
[void]$t.AppendLine('#include "ps2_runtime.h"')
[void]$t.AppendLine('#include <cstddef>')
# Addresses that jalr_entry_fallback = false left without an entry. The main program's register_functions.cpp binds its own; those of
# the overlays and MAINX are not compiled, so they are bound here: a call, a handler or a callback that goes to one stops the game.
[void]$t.AppendLine('static void gtaSaDroppedEntry(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime)')
[void]$t.AppendLine('{')
[void]$t.AppendLine('    runtime->reportMissingFunction(rdram, ctx, ctx->pc, 0u, PS2Runtime::GuestBranchKind::IndirectJump, "dropped entry (jalr_entry_fallback)");')
[void]$t.AppendLine('    runtime->requestStop();')
[void]$t.AppendLine('}')
function Read-DroppedEntries([string]$Path) {
    $text = [IO.File]::ReadAllText($Path)
    $begin = $text.IndexOf('kDroppedEntries[] = {')
    if ($begin -lt 0) { return }
    $end = $text.IndexOf('};', $begin)
    foreach ($m in [regex]::Matches($text.Substring($begin, $end - $begin), '0x([0-9a-f]+)u')) { $m.Groups[1].Value }
}
$counts = @{}; $dropped = @{}; $ovlAliasTotal = 0; $aliasStats = New-Object Collections.Generic.List[string]
foreach ($n in $overlays.Keys) {
    $seen = @{}; $rows = New-Object Collections.Generic.List[string]; $decl = @{}
    $ar = [GtaSaChunkAliasScanner]::Build((Join-Path $OvlRoot $n), $null)
    $aliasStats.Add((Format-AliasStats $n $ar)); $ovlAliasTotal += $ar.Aliases.Count
    foreach ($l in [IO.File]::ReadLines((Join-Path $OvlRoot "$n\register_functions.cpp"))) {
        if ($l -match '\] = (OVL_[A-Za-z0-9_]+); // 0x([0-9a-f]+)$') {
            $pc = $matches[2]; $fn = $matches[1]
            $pcv = [Convert]::ToUInt32($pc, 16)
            if (-not $seen.ContainsKey($pc) -and $ar.Aliases.ContainsKey($pcv)) { $fn = $ar.Aliases[$pcv] }
            $decl[$matches[1]] = 1; $decl[$fn] = 1
            if (-not $seen.ContainsKey($pc)) { $seen[$pc] = 1; $rows.Add("    {0x${pc}u, &$fn},") }
        }
    }
    foreach ($fn in ($decl.Keys | Sort-Object)) { [void]$t.AppendLine("void ${fn}(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);") }
    $counts[$n] = $rows.Count
    foreach ($pc in (Read-DroppedEntries (Join-Path $OvlRoot "$n\register_functions.cpp"))) { if (-not $seen.ContainsKey($pc)) { $seen[$pc] = 1; $rows.Add("    {0x${pc}u, &gtaSaDroppedEntry},") } }
    $dropped[$n] = $rows.Count - $counts[$n]
    [void]$t.AppendLine("extern const PS2Runtime::OverlayFunctionEntry g_ovl_${n}[] = {")
    foreach ($r in $rows) { [void]$t.AppendLine($r) }
    [void]$t.AppendLine('};')
    [void]$t.AppendLine("extern const std::size_t g_ovl_${n}_count = sizeof(g_ovl_${n}) / sizeof(g_ovl_${n}[0]);")
}
# MAINX: main-ELF functions missing from the main build (pointer-only/leaf functions); same table shape.
$mainxRows = New-Object Collections.Generic.List[string]; $mainxDecl = @{}; $mainxSeen = @{}
if ($MainX -and (Test-Path (Join-Path $MainX 'register_functions.cpp'))) {
    foreach ($l in [IO.File]::ReadLines((Join-Path $MainX 'register_functions.cpp'))) {
        if ($l -match '\] = (MAINX_[A-Za-z0-9_]+); // 0x([0-9a-f]+)$') { $pc = $matches[2]; $mainxDecl[$matches[1]] = 1; if (-not $mainxSeen.ContainsKey($pc)) { $mainxSeen[$pc] = 1; $mainxRows.Add("    {0x${pc}u, &$($matches[1])},") } }
    }
    foreach ($pc in (Read-DroppedEntries (Join-Path $MainX 'register_functions.cpp'))) { if (-not $mainxSeen.ContainsKey($pc)) { $mainxSeen[$pc] = 1; $mainxRows.Add("    {0x${pc}u, &gtaSaDroppedEntry},") } }
}
foreach ($fn in ($mainxDecl.Keys | Sort-Object)) { [void]$t.AppendLine("void ${fn}(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);") }
[void]$t.AppendLine('extern const PS2Runtime::OverlayFunctionEntry g_mainx[] = {')
foreach ($r in $mainxRows) { [void]$t.AppendLine($r) }
if ($mainxRows.Count -eq 0) { [void]$t.AppendLine('    {0u, nullptr},') }
[void]$t.AppendLine('};')
[void]$t.AppendLine('extern const std::size_t g_mainx_count = sizeof(g_mainx) / sizeof(g_mainx[0]);')
Write-IfChanged (Join-Path $Out 'overlay_tables.cpp') $t.ToString()

# 3) game override
# Main-ELF chunk aliases: the main table is compiled into the main build, so they are applied at
# override time with runtime.replaceFunction (owner symbols are declared in the main header).
$mainDeclared = [GtaSaChunkAliasScanner]::ReadDeclarations((Join-Path $Main 'ps2_recompiled_functions.h'))
$mar = [GtaSaChunkAliasScanner]::Build($Main, $mainDeclared)
$aliasStats.Insert(0, (Format-AliasStats 'MAIN' $mar))
$o = New-Object Text.StringBuilder
[void]$o.AppendLine('// AUTO-GENERATED by Generate-NativeGlue.ps1 - GTA San Andreas (SLUS-20946, v3.00) overlay support')
[void]$o.AppendLine('#include "ps2_runtime.h"')
[void]$o.AppendLine('#include "game_overrides.h"')
[void]$o.AppendLine('#include <cstddef>')
[void]$o.AppendLine('#include <iostream>')
[void]$o.AppendLine('#include "../gta_sa_libcdvd_fixes.inc"')
[void]$o.AppendLine('#include "../gta_sa_frontend.inc"')
[void]$o.AppendLine('#include "../gta_sa_postfx_fix.inc"')
[void]$o.AppendLine('#include "../gta_sa_pcinput.inc"')
[void]$o.AppendLine('#include "../gta_sa_wheels.inc"')
foreach ($n in $overlays.Keys) { [void]$o.AppendLine("extern const PS2Runtime::OverlayFunctionEntry g_ovl_${n}[]; extern const std::size_t g_ovl_${n}_count;") }
[void]$o.AppendLine('extern const PS2Runtime::OverlayFunctionEntry g_mainx[]; extern const std::size_t g_mainx_count;')
[void]$o.AppendLine('#include <cstdlib>')
[void]$o.AppendLine('// Main-ELF chunk aliases: {chunk pc, containing owner}; the owner''s resume switch has a case for pc.')
$mainOwners = New-Object 'Collections.Generic.SortedSet[string]' ([StringComparer]::Ordinal)
foreach ($v in $mar.Aliases.Values) { [void]$mainOwners.Add($v) }
foreach ($fn in $mainOwners) { [void]$o.AppendLine("void ${fn}(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);") }
[void]$o.AppendLine('namespace {')
[void]$o.AppendLine('const PS2Runtime::OverlayFunctionEntry kGtaSaMainChunkAliases[] = {')
foreach ($kv in $mar.Aliases.GetEnumerator()) { [void]$o.AppendLine(('    {{0x{0:x}u, &{1}}},' -f $kv.Key, $kv.Value)) }
if ($mar.Aliases.Count -eq 0) { [void]$o.AppendLine('    {0u, nullptr},') }
[void]$o.AppendLine('};')
[void]$o.AppendLine("constexpr std::size_t kGtaSaOverlayChunkAliases = ${ovlAliasTotal}u; // already folded into overlay_tables.cpp")
[void]$o.AppendLine('void applyGtaSaOverlays(PS2Runtime &runtime)')
[void]$o.AppendLine('{')
[void]$o.AppendLine('    // Chunk aliases first: MAINX and the libcdvd/glue overrides below still win for their addresses.')
[void]$o.AppendLine('    std::size_t mainChunkAliases = 0;')
[void]$o.AppendLine('    if (std::getenv("PS2X_NO_CHUNK_ALIAS") == nullptr)')
[void]$o.AppendLine('        for (const auto &a : kGtaSaMainChunkAliases)')
[void]$o.AppendLine('            if (a.fn != nullptr && runtime.replaceFunction(a.pc, a.fn))')
[void]$o.AppendLine('                ++mainChunkAliases;')
[void]$o.AppendLine('    std::cout << "[gta_sa] chunk aliases: main " << mainChunkAliases << ", overlays " << kGtaSaOverlayChunkAliases << std::endl;')
[void]$o.AppendLine('    // MWo3 overlays: loaded by FUN_003c6bc0 to 0x0088E400; header magic at +0, overlay id at +4.')
[void]$o.AppendLine('    runtime.configureOverlayWindow(0x0088E400u, 0x008A5C80u, 0x336F574Du /* "MWo3" */, 4u);')
foreach ($n in $overlays.Keys) { [void]$o.AppendLine("    runtime.registerOverlayTable($($overlays[$n])u, g_ovl_${n}, g_ovl_${n}_count);") }
[void]$o.AppendLine('    std::cout << "[gta_sa] registered 8 MWo3 overlay tables for window 0x88E400-0x8A5C80" << std::endl;')
[void]$o.AppendLine('    // MAINX: fill only EMPTY main-table slots (never replace main-build code).')
[void]$o.AppendLine('    std::size_t mainxBound = 0;')
[void]$o.AppendLine('    for (std::size_t i = 0; i < g_mainx_count; ++i)')
[void]$o.AppendLine('        if (g_mainx[i].fn != nullptr && !runtime.hasFunction(g_mainx[i].pc) && runtime.replaceFunction(g_mainx[i].pc, g_mainx[i].fn))')
[void]$o.AppendLine('            ++mainxBound;')
[void]$o.AppendLine('    std::cout << "[gta_sa] MAINX filled " << mainxBound << " of " << g_mainx_count << " entries" << std::endl;')
[void]$o.AppendLine('    gta_sa_frontend::apply(runtime);')
[void]$o.AppendLine('    gta_sa_postfx_fix::apply(runtime);')
[void]$o.AppendLine('    gta_sa_pcinput::apply(runtime);')
[void]$o.AppendLine('    gta_sa_wheels::apply(runtime); // after pcinput: default on only in PC-keys mode')
[void]$o.AppendLine('#if GTA_HAVE_GS_SCALE')
[void]$o.AppendLine('    gta_sa_pcmenu::followAlways(); // after the wheels, which set the overlay callback')
[void]$o.AppendLine('#endif')
[void]$o.AppendLine('    gta_sa_libcdvd::apply(runtime);')
[void]$o.AppendLine('}')
[void]$o.AppendLine('}')
[void]$o.AppendLine('PS2_REGISTER_GAME_OVERRIDE("GTA San Andreas (USA v3.00) overlays", "SLUS_209.46", 0x00100008u, 0xC66FCAE1u, applyGtaSaOverlays);')
Write-IfChanged (Join-Path $Out 'gta_sa_override.cpp') $o.ToString()

"header: $((Get-Item (Join-Path $Out 'include\ps2_recompiled_functions.h')).Length) bytes"
foreach ($n in $overlays.Keys) { "  table {0,-9} id={1} entries={2} dropped={3}" -f $n, $overlays[$n], $counts[$n], $dropped[$n] }
$aliasStats
"chunk aliases: main $($mar.Aliases.Count), overlays $ovlAliasTotal (generator {0:n1} s)" -f $sw.Elapsed.TotalSeconds
