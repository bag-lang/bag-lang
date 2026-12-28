# bagc: the Bag-Lang developer toolchain's front door (Windows PowerShell 5.1 or later).
# It assembles the source text and starts bagc-modules and bagc-native.exe. It compiles
# nothing itself, and it starts no assembler, linker or C compiler. bagc-modules
# elaborates modules, and bagc-native. Keep in step with bin/bagc.
$ErrorActionPreference = 'Stop'
# Under a UTF-8 console code page, .NET Framework's process-input writer sends a byte order mark before the first
# write, so a child would read EF BB BF first. Same code page, no mark. Only changes anything when it is already 65001.
try {
    if ([Console]::InputEncoding.CodePage -eq 65001) { [Console]::InputEncoding = New-Object Text.UTF8Encoding($false) }
} catch { }
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $Here
$Compiler = Join-Path $Here 'bagc-native.exe'
$Services = @('files', 'clock', 'console', 'window')
# PowerShell's location (Set-Location, cd) is not the process's working directory, which .NET and the
# tools started here use. Relative paths are the user's, so both follow the location (W3, D-39).
$UserDir = (Get-Location -PSProvider FileSystem).ProviderPath
try { [Environment]::CurrentDirectory = $UserDir } catch { }
function Full-Path([string]$p) {
    if ([IO.Path]::IsPathRooted($p)) { return $p }
    return [IO.Path]::Combine($UserDir, $p)
}

function Usage([int]$code) {
    $t = @'
usage:
  bagc build [-o OUT] [--target T] [--allow S] [--profile P] [--allocation-budget N] [--call-budget N] [--module-path D] [--manifest] [-O 0|1|2|3] FILE...
  bagc check [--allow S] [--profile P] [--allocation-budget N] [--call-budget N] [--module-path D] FILE...
  bagc explain CODE
  bagc version
  bagc lsp      a language server on standard input and output (experimental)

  --target T    x86_64-windows or x86_64-linux (default: this host)
  --allow S     host services, comma separated: files, clock, console, window, foreign
                (foreign: C imports, EXPERIMENTAL B5, object or header output only)
  --emit E      exe (default), object (a relocatable ELF or COFF object) or header (a library's C header)
  --library     a library (B5 exports, P_init/P_shutdown/P_abi_version) instead of a program; needs --lib-prefix
  --lib-prefix P  the object's symbol prefix (a C identifier, at most 64 bytes)
  --ffi-allow N   the C symbols the program may import, comma separated (needs --allow foreign)
  --stack-budget N  embedded library host-stack byte budget (4096..2147483647; default 327680; needs --library)
  --profile P   bounded (default) or general (EXPERIMENTAL)
  --allocation-budget N  general profile only: live element bytes budget (past it, Alloc.EXHAUSTED)
  --call-budget N        general profile only: active call limit (past it, exit 4)
  --module-path D  one more directory to search for modules (repeatable); lib/ is searched last
  --manifest    also write OUT.manifest.json
  -O L          optimization level, explicit opt-in (EXPERIMENTAL, A8): 0 none, 1 whole-program
                reachability, 2 reachability + scalar/CFG, 3 backend regalloc/fusion/peepholes; default: 0
  FILE...       one entry file, which may `use` modules; several files are concatenated first

exit status: 0 built; 1 the source was rejected; 2 usage; 4 host resource exhausted; 5 the compiler failed
'@
    [Console]::Error.WriteLine($t)
    exit $code
}

function Diagnostic-Text([string]$code) {
    $p = Join-Path $Root 'share\diagnostics.tsv'
    if (Test-Path -LiteralPath $p) {
        foreach ($l in [IO.File]::ReadAllLines($p)) {
            $f = $l -split "`t"
            if ($f[0] -eq $code) { return $f }
        }
    }
    return $null
}

function Sha256([byte[]]$b) {
    $h = [Security.Cryptography.SHA256]::Create().ComputeHash($b)
    return ([BitConverter]::ToString($h) -replace '-', '').ToLowerInvariant()
}

# $s as a JSON string (RFC 8259): quote and backslash escaped, control characters as \u00XX (W3, D-05).
function Json-Str([string]$s) {
    $sb = New-Object Text.StringBuilder
    [void]$sb.Append([char]34)
    foreach ($ch in $s.ToCharArray()) {
        $n = [int]$ch
        if ($n -eq 34 -or $n -eq 92) { [void]$sb.Append([char]92); [void]$sb.Append($ch) }
        elseif ($n -lt 32) { [void]$sb.Append(('\u{0:x4}' -f $n)) }
        else { [void]$sb.Append($ch) }
    }
    [void]$sb.Append([char]34)
    return $sb.ToString()
}

if ($args.Count -eq 0) { Usage 2 }
$cmd = $args[0]

if ($cmd -eq 'version' -or $cmd -eq '--version') {
    [Console]::Out.Write([IO.File]::ReadAllText((Join-Path $Root 'VERSION')))
    Write-Output ('compiler sha256 ' + (Sha256 ([IO.File]::ReadAllBytes($Compiler))))
    exit 0
}
if ($cmd -eq 'explain') {
    if ($args.Count -ne 2) { Usage 2 }
    $f = Diagnostic-Text $args[1].ToUpperInvariant()
    if ($null -eq $f) { [Console]::Error.WriteLine("bagc: no diagnostic $($args[1])"); exit 2 }
    Write-Output "$($f[0]): $($f[1])"
    Write-Output $f[2]
    exit 0
}
if ($cmd -eq 'lsp') {
    if ($args.Count -gt 1) {
        [Console]::Error.WriteLine('bagc: lsp takes no command-line options (configure general profile via LSP initialize initializationOptions: {"profile":"general"})')
        exit 2
    }
    # Not `&`: PowerShell can re-encode a native command's output, and these streams are binary frames.
    # With nothing redirected, the server inherits this process's handles.
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = Join-Path $Here 'bag-lsp.exe'
    $psi.WorkingDirectory = $UserDir
    $psi.UseShellExecute = $false
    $p = [Diagnostics.Process]::Start($psi)
    $p.WaitForExit()
    exit $p.ExitCode
}
if ($cmd -ne 'build' -and $cmd -ne 'check') { Usage 2 }

$out = $null; $target = 'x86_64-windows'; $profile_ = 'bounded'; $allocBudget = $null; $callBudget = $null; $allow = @(); $files = @(); $manifest = $false; $paths = @()
$foreign = $false; $emit = 'exe'; $library = $false; $libPrefix = $null; $ffiAllow = @(); $stackBudget = $null
$optLevel = $null
# A C identifier of at most $max bytes outside the reserved COFF import namespace (A2.10).
function Check-CName([string]$opt, [string]$name, [int]$max) {
    if ($name -cnotmatch '^[A-Za-z_][A-Za-z0-9_]*$') { [Console]::Error.WriteLine("bagc: $opt takes C identifiers, not '$name'"); exit 2 }
    if ($name.StartsWith('__imp_', [StringComparison]::Ordinal)) { [Console]::Error.WriteLine("bagc: ${opt}: '$name' is in the reserved __imp_ namespace"); exit 2 }
    if ($name.Length -gt $max) { [Console]::Error.WriteLine("bagc: ${opt}: '$name' is longer than $max bytes"); exit 2 }
}
$i = 1
while ($i -lt $args.Count) {
    $a = [string]$args[$i]
    if ($a -ceq '-o' -and $cmd -eq 'build') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        $out = [string]$args[$i]
        if ($out -eq '') { [Console]::Error.WriteLine('bagc: -o needs a file name'); Usage 2 }
    }
    elseif ($a -ceq '--target') { $i++; if ($i -ge $args.Count) { Usage 2 }; $target = [string]$args[$i] }
    elseif ($a -ceq '--profile') { $i++; if ($i -ge $args.Count) { Usage 2 }; $profile_ = [string]$args[$i] }
    elseif ($a -ceq '--allocation-budget') { $i++; if ($i -ge $args.Count) { Usage 2 }; $allocBudget = [string]$args[$i] }
    elseif ($a -ceq '--call-budget') { $i++; if ($i -ge $args.Count) { Usage 2 }; $callBudget = [string]$args[$i] }
    elseif ($a -ceq '--host-stack') { [Console]::Error.WriteLine('bagc: --host-stack applies to the hosted C++ compiler (bagc0) only, not packaged native bagc-general'); exit 2 }
    elseif ($a -ceq '--allow') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        foreach ($s in ([string]$args[$i]) -split ',') {
            if ($s -eq '' -or $s -ceq 'none') { continue }
            if ($s -ceq 'foreign') { $foreign = $true; continue }
            if ($Services -cnotcontains $s) { [Console]::Error.WriteLine("bagc: unknown host service '$s'; known: $($Services -join ', '), foreign"); exit 2 }
            $allow += $s
        }
    }
    elseif ($a -ceq '--emit' -and $cmd -eq 'build') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        $emit = [string]$args[$i]
        if ($emit -cne 'exe' -and $emit -cne 'object' -and $emit -cne 'header') { [Console]::Error.WriteLine('bagc: --emit takes exe, object or header'); exit 2 }
    }
    elseif ($a -ceq '--library' -and $cmd -eq 'build') { $library = $true }
    elseif ($a -ceq '--lib-prefix' -and $cmd -eq 'build') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        $libPrefix = [string]$args[$i]
        Check-CName '--lib-prefix' $libPrefix 64
    }
    elseif ($a -ceq '--ffi-allow' -and $cmd -eq 'build') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        foreach ($n in ([string]$args[$i]) -split ',') {
            Check-CName '--ffi-allow' $n 255
            if ($ffiAllow -ccontains $n) { [Console]::Error.WriteLine("bagc: --ffi-allow names $n twice"); exit 2 }
            $ffiAllow += $n
        }
    }
    elseif ($a -ceq '--stack-budget' -and $cmd -eq 'build') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        $stackBudget = [string]$args[$i]
    }
    elseif ($a -ceq '-O' -or $a -ceq '-O0' -or $a -ceq '-O1' -or $a -ceq '-O2' -or $a -ceq '-O3') {
        # A8 (#148): explicit opt-in only; with no -O nothing is sent (historical header).
        if ($cmd -ne 'build') { [Console]::Error.WriteLine('bagc: -O is an option of build'); Usage 2 }
        if ($a -ceq '-O') { $i++; if ($i -ge $args.Count) { Usage 2 }; $lvl = [string]$args[$i] } else { $lvl = $a.Substring(2) }
        if ($lvl -cne '0' -and $lvl -cne '1' -and $lvl -cne '2' -and $lvl -cne '3') { [Console]::Error.WriteLine('bagc: -O takes 0, 1, 2 or 3'); exit 2 }
        $optLevel = $lvl
    }
    elseif ($a -ceq '--module-path') {
        $i++; if ($i -ge $args.Count) { Usage 2 }
        $paths += [string]$args[$i]
    }
    elseif ($a -ceq '--manifest') {
        # A check writes no image, so there is nothing for a manifest to describe (W3, D-31).
        if ($cmd -ne 'build') { [Console]::Error.WriteLine('bagc: --manifest is an option of build'); Usage 2 }
        $manifest = $true
    }
    elseif ($a.StartsWith('-')) { [Console]::Error.WriteLine("bagc: unknown option $a"); Usage 2 }
    else { $files += $a }
    $i++
}
# A2.10 (B5, Review R2): FFI options reach the compiler only as the header lines written below.
if ($foreign -and $emit -ceq 'exe') { [Console]::Error.WriteLine('bagc: --allow foreign requires --emit object or --emit header (link the object with the C code)'); exit 2 }
if ($ffiAllow.Count -gt 0 -and -not $foreign) { [Console]::Error.WriteLine('bagc: --ffi-allow requires --allow foreign'); exit 2 }
if ($library -and ($emit -ceq 'exe' -or $null -eq $libPrefix)) { [Console]::Error.WriteLine('bagc: --library requires --emit object or --emit header, and --lib-prefix'); exit 2 }
if ($null -ne $optLevel -and $emit -ceq 'header') { [Console]::Error.WriteLine('bagc: -O applies to code generation, not to --emit header'); exit 2 }
if ($emit -ceq 'header' -and -not $library) { [Console]::Error.WriteLine('bagc: --emit header requires --library'); exit 2 }
if ($null -ne $libPrefix -and $emit -ceq 'exe') { [Console]::Error.WriteLine('bagc: --lib-prefix requires --emit object or --emit header'); exit 2 }
if ($target -cne 'x86_64-windows' -and $target -cne 'x86_64-linux') { [Console]::Error.WriteLine("bagc: unknown target $target"); exit 2 }
if ($profile_ -cne 'bounded' -and $profile_ -cne 'general') { [Console]::Error.WriteLine("bagc: unknown profile $profile_"); exit 2 }
if ($null -ne $allocBudget) {
    if ($profile_ -cne 'general') { [Console]::Error.WriteLine('bagc: --allocation-budget requires --profile general'); exit 2 }
    $v64 = [int64]0
    if ($allocBudget -notmatch '^[0-9]+$' -or -not [int64]::TryParse($allocBudget, [ref]$v64) -or $v64 -lt 0) {
        [Console]::Error.WriteLine("bagc: invalid --allocation-budget '$allocBudget'"); exit 2
    }
}
if ($null -ne $callBudget) {
    if ($profile_ -cne 'general') { [Console]::Error.WriteLine('bagc: --call-budget requires --profile general'); exit 2 }
    $v32 = [int32]0
    if ($callBudget -notmatch '^[0-9]+$' -or -not [int32]::TryParse($callBudget, [ref]$v32) -or $v32 -lt 0) {
        [Console]::Error.WriteLine("bagc: invalid --call-budget '$callBudget'"); exit 2
    }
}
if ($null -ne $stackBudget) {
    if (-not $library) { [Console]::Error.WriteLine('bagc: --stack-budget requires --library'); exit 2 }
    $vsb = [int32]0
    if ($stackBudget -notmatch '^[0-9]+$' -or -not [int32]::TryParse($stackBudget, [ref]$vsb) -or $vsb -lt 4096) {
        [Console]::Error.WriteLine("bagc: invalid --stack-budget '$stackBudget' (expected 4096..2147483647)"); exit 2
    }
}
$CompilerName = 'bagc-native'
if ($profile_ -ceq 'general') {
    $Compiler = Join-Path $Here 'bagc-general.exe'
    $CompilerName = 'bagc-general'
    if (-not [IO.File]::Exists($Compiler)) {
        [Console]::Error.WriteLine("bagc: missing general compiler: $Compiler")
        exit 5
    }
}
if ($files.Count -eq 0) { Usage 2 }

# The services in their fixed order.
$ordered = @($Services | Where-Object { $allow -ccontains $_ })

$src = New-Object IO.MemoryStream
$map = @()
$line = 1
# The map has one entry per file: its name, its first line in the source, its line count, and the
# position of the end of the file in its own terms. A last line without LF gets one, so that the next
# file starts on a new line; the compiler then places the end of the file after that LF, which in the
# file's own terms is just after its last byte (W3, D-43).
function Add-Source([string]$p) {
    $full = Full-Path $p
    $b = $null
    try { if ([IO.File]::Exists($full)) { $b = [IO.File]::ReadAllBytes($full) } } catch { $b = $null }
    if ($null -eq $b) { [Console]::Error.WriteLine("bagc: cannot read $p"); exit 2 }
    $src.Write($b, 0, $b.Length)
    $n = 0
    foreach ($c in $b) { if ($c -eq 10) { $n++ } }
    if ($b.Length -gt 0 -and $b[$b.Length - 1] -ne 10) {
        $src.WriteByte(10)
        $n++
        $lastLen = $b.Length - ([Array]::LastIndexOf($b, [byte]10) + 1)
        $eof = @($n, ($lastLen + 1))
    } else {
        $eof = @(($n + 1), 1)
    }
    $script:map += , @($p, $script:line, $n, $eof[0], $eof[1])
    $script:line += $n
}

function Run-Tool([string]$exe, [byte[]]$in) {
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $UserDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    try { $proc = [Diagnostics.Process]::Start($psi) }
    catch { [Console]::Error.WriteLine("bagc: cannot start ${exe}: $_"); exit 5 }
    $errTask = $proc.StandardError.ReadToEndAsync()
    $outStream = New-Object IO.MemoryStream
    $copy = $proc.StandardOutput.BaseStream.CopyToAsync($outStream)
    try {
        $proc.StandardInput.BaseStream.Write($in, 0, $in.Length)
        $proc.StandardInput.BaseStream.Flush()
        $proc.StandardInput.Close()
    } catch { }
    $copy.Wait()
    $proc.WaitForExit()
    return @{ rc = $proc.ExitCode; out = $outStream.ToArray(); err = $errTask.Result }
}

function Report([string]$code, [int]$local, [int]$col, [string]$file) {
    $text = $null
    $d = Diagnostic-Text $code
    $what = if ($null -ne $d) { $d[1] } else { 'see the diagnostics guide' }
    [Console]::Error.WriteLine("${file}:${local}:${col}: error ${code}: $what")
    try {
        $full = Full-Path $file
        $all = [IO.File]::ReadAllLines($full, [Text.Encoding]::GetEncoding(28591))
        if ($local -ge 1 -and $local -le $all.Length) {
            $text = $all[$local - 1]
            [Console]::Error.WriteLine("    $text")
            $pad = ''
            for ($k = 1; $k -lt $col -and $k -le $text.Length; $k++) { $pad += if ($text[$k - 1] -eq "`t") { "`t" } else { ' ' } }
            [Console]::Error.WriteLine("    $pad^")
        }
    } catch { }
    if ($null -ne $d) { [Console]::Error.WriteLine("  hint: $($d[2])") }
    exit 1
}

# The file, line and column of a position in the concatenation. The end of the last file lies just
# past its lines, and is reported where it is in that file (W3, D-43).
function Report-In-Source([string]$code, [int]$l, [int]$col, $within) {
    if ($null -eq $within) { $within = $script:map }
    foreach ($m in $within) {
        if ($l -ge $m[1] -and $l -lt ($m[1] + $m[2])) { Report $code ($l - $m[1] + 1) $col $m[0] }
    }
    if ($within.Count -gt 0) {
        $m = $within[$within.Count - 1]
        if ($l -eq ($m[1] + $m[2]) -and $col -eq 1) { Report $code $m[3] $m[4] $m[0] }
    }
    Report $code $l $col '<input>'
}

$concat = $null
$partials = @()
try {
# Modules (docs/COMPOSITION.md): the entry file, or the concatenation, elaborated to the flat text. With
# no module syntax the map is empty, and the source goes on as it is. The search list is the first
# file's directory, then --module-path, then lib/.
foreach ($p in $files) { Add-Source $p }
$userSource = $src.ToArray()
$userMap = $map
$entry = [string]$files[0]
if ($files.Count -gt 1) {
    $concat = [IO.Path]::GetTempFileName()
    [IO.File]::WriteAllBytes($concat, $userSource)
    $entry = $concat
}
$first = [string]$files[0]
$cut = [Math]::Max($first.LastIndexOf('/'), $first.LastIndexOf('\'))
$dir = if ($cut -ge 0) { $first.Substring(0, $cut + 1) } else { '' }
$libRoot = Join-Path $Root 'lib'
function Directives([string]$what) {
    $t = "$what`n"
    if ($profile_ -ceq 'general') { $t += "profile general`n" }
    $t += "root $dir`n"
    foreach ($d in $paths) { $t += "path $d`n" }
    $t += "path $libRoot`nentry $entry`n"
    return [Text.Encoding]::UTF8.GetBytes($t)
}
$Elaborator = Join-Path $PSScriptRoot 'bagc-modules.exe'
$r = Run-Tool $Elaborator (Directives 'map')
if ($r.rc -eq 1) {
    $t = [Text.Encoding]::UTF8.GetString($r.out)
    if ($t -cmatch '^([LPTM]\d{3}) (\d+):(\d+)(?: (\S+))?\r?\n$') {
        $code = $Matches[1]; $l = [int]$Matches[2]; $col = [int]$Matches[3]; $module = $Matches[4]
        if (-not $module) { Report-In-Source $code $l $col $null }
        # A module's file: the first readable regular file in the search list, as the elaborator found it.
        $rel = ($module -replace '::', '/') + '.bag'
        $found = $rel
        foreach ($d in (@($dir) + $paths + @($libRoot))) {
            $try = if ($d -eq '' -or $d.EndsWith('/') -or $d.EndsWith('\')) { "$d$rel" } else { "$d/$rel" }
            $full = Full-Path $try
            if ([IO.File]::Exists($full)) {
                try { [IO.File]::OpenRead($full).Dispose(); $found = $try; break } catch { }
            }
        }
        Report $code $l $col $found
    }
}
if ($r.rc -eq 4) { [Console]::Error.WriteLine($r.err.TrimEnd()); exit 4 }
if ($r.rc -ne 0) { [Console]::Error.WriteLine("bagc: the module elaborator failed, exit status $($r.rc)"); [Console]::Error.WriteLine($r.err); exit 5 }
$moduleMap = [Text.Encoding]::UTF8.GetString($r.out)
$moduleFiles = @{}
$moduleEntries = New-Object Collections.ArrayList
$flatLines = 0
if ($moduleMap.Length -gt 0) {
    $f = Run-Tool $Elaborator (Directives 'flat')
    if ($f.rc -eq 4) { [Console]::Error.WriteLine($f.err.TrimEnd()); exit 4 }
    if ($f.rc -ne 0) { [Console]::Error.WriteLine("bagc: the module elaborator failed"); [Console]::Error.WriteLine($f.err); exit 5 }
    foreach ($ml in ($moduleMap -split "`n")) {
        if ($ml -eq '') { continue }
        $q = $ml.Split(' ', 4)
        if ($q[0] -ceq 'file') { $moduleFiles[[int]$q[1]] = @($q[2], $q[3]) }
        else {
            $a0 = $q[0].Split(':'); $a1 = $q[2].Split(':')
            [void]$moduleEntries.Add(@([int]$a0[0], [int]$a0[1], [int]$q[1], [int]$a1[0], [int]$a1[1]))
        }
    }
    $src = New-Object IO.MemoryStream
    $src.Write($f.out, 0, $f.out.Length)
    foreach ($c in $f.out) { if ($c -eq 10) { $flatLines++ } }
    $line = $flatLines + 1
    # The user's files are behind the flat text now: the map goes on with the library files only.
    $map = @()
}

# The library sources, after the program.
if ($ordered.Count -gt 0) {
    Add-Source (Join-Path $Root 'lib\sys\00-sys.bag')
    foreach ($s in $ordered) { Add-Source (Join-Path $Root "lib\sys\$s.bag") }
}
$source = $src.ToArray()

# The header lines in the order bagc-native reads them (selfhost/drivers/native.bag main): target,
# then the profile (and optional budget/calls lines), then the services (W3 D-01, W8 D-15).
$head = "target $target`n"
if ($profile_ -ceq 'general') { $head += "profile general`n" }
if ($null -ne $allocBudget) { $head += "budget $allocBudget`n" }
if ($null -ne $callBudget) { $head += "calls $callBudget`n" }
$allowLine = @($ordered)
if ($foreign) { $allowLine += 'foreign' }
if ($allowLine.Count -gt 0) { $head += 'allow ' + ($allowLine -join ' ') + "`n" }
if ($emit -ceq 'object') { $head += "output object`n" }
if ($emit -ceq 'header') { $head += "output header`n" }
if ($library) { $head += "library`n" }
if ($null -ne $libPrefix) { $head += "libprefix $libPrefix`n" }
if ($ffiAllow.Count -gt 0) { $head += 'ffi-allow ' + ($ffiAllow -join ',') + "`n" }
if ($null -ne $stackBudget) { $head += "stackbudget $stackBudget`n" }
if ($optLevel -ceq '0') { $head += "optimize none`n" }
if ($optLevel -ceq '1') { $head += "optimize reach`noptreport`n" }
if ($optLevel -ceq '2') { $head += "optimize scalar`noptreport`n" }
if ($optLevel -ceq '3') { $head += "optimize backend`noptreport`n" }
# The compiler reads its optional header lines before the source. A source that begins with one
# would stand in for a command-line option, so it is refused (Review R2; tools/b9/bagc_native.py).
$firstLine = [Text.Encoding]::ASCII.GetString($source, 0, [Math]::Min($source.Length, 4096)).Split([char]10)[0]
if ($firstLine -cin @('profile general', 'output object', 'output header', 'library', 'faultinject', 'optreport') -or
    $firstLine -cmatch '^(budget |calls |allow |libprefix |ffi-allow |stackbudget |optimize )') {
    [Console]::Error.WriteLine('bagc: native compiler options belong on the command line, outside the source file')
    exit 2
}
$hb = [Text.Encoding]::ASCII.GetBytes($head)
$stdin = New-Object byte[] ($hb.Length + $source.Length)
[Array]::Copy($hb, 0, $stdin, 0, $hb.Length)
[Array]::Copy($source, 0, $stdin, $hb.Length, $source.Length)

$c = Run-Tool $Compiler $stdin
$rc = $c.rc
$image = $c.out
$errText = $c.err

$oneLine = [Text.Encoding]::ASCII.GetString($image, 0, [Math]::Min($image.Length, 40))
if ($rc -eq 1 -and $oneLine -cmatch '^([LPTF]\d{3}) (\d+):(\d+)\n$') {
    $code = $Matches[1]; $l = [int]$Matches[2]; $col = [int]$Matches[3]
    if ($moduleEntries.Count -gt 0 -and $l -le $flatLines) {
        # The flat text's position, back through the elaborator's map.
        $best = $null
        foreach ($e in $moduleEntries) {
            if ($e[0] -gt $l -or ($e[0] -eq $l -and $e[1] -gt $col)) { break }
            $best = $e
        }
        $mf = $moduleFiles[$best[2]][1]
        $ml = $best[3] + $l - $best[0]
        $mc = if ($best[0] -eq $l) { $best[4] + $col - $best[1] } else { $col }
        if ($null -ne $concat -and $mf -ceq $concat) { Report-In-Source $code $ml $mc $userMap }
        Report $code $ml $mc $mf
    }
    if ($moduleEntries.Count -gt 0 -and $l -eq ($flatLines + 1) -and $col -eq 1 -and $map.Count -eq 0) {
        # The end of the flat text, which ends with LF, with no library after it: the end of the root,
        # which is last, where it is in the user's files (MODULES 5.2, 7.3; W4, D-23).
        $last = $userMap[$userMap.Count - 1]
        Report-In-Source $code ($last[1] + $last[2]) 1 $userMap
    }
    Report-In-Source $code $l $col $null
}
$errTrim = $errText.TrimEnd()
[string[]]$errLines = if ($errTrim.Length -gt 0) { $errTrim -split '\r?\n' } else { @() }
$lastErr = if ($errLines.Length -gt 0) { $errLines[$errLines.Length - 1] } else { '' }
$hasHostExhausted = @($errLines | Where-Object { $_ -cmatch '^bag native: host resource exhausted:' }).Count -gt 0
if ($rc -eq 4 -or ($rc -eq 1 -and $lastErr -ceq 'return 4' -and $hasHostExhausted)) {
    $shown = @($errLines | Where-Object { $_ -cne 'return 4' })
    if ($shown.Count -gt 0) { [Console]::Error.WriteLine(($shown -join "`n")) }
    elseif ($errTrim.Length -gt 0) { [Console]::Error.WriteLine($errTrim) }
    exit 4
}
if ($rc -ne 0 -or $lastErr -cne 'return 0') {
    [Console]::Error.WriteLine("bagc: the compiler failed, exit status $rc")
    [Console]::Error.WriteLine($errTrim)
    exit 5
}
# A8 Phase II/III (O-06): verify authoritative optimization-pass summaries for -O1/-O2/-O3.
$optReachSum = $null
$optScalarSum = $null
$optBackendSum = $null
if ($optLevel -ceq '1' -or $optLevel -ceq '2' -or $optLevel -ceq '3') {
    $rLines = @($errLines | Where-Object { $_ -cmatch '^opt pass reach ' })
    $sLines = @($errLines | Where-Object { $_ -cmatch '^opt pass scalar ' })
    $bLines = @($errLines | Where-Object { $_ -cmatch '^opt pass backend ' })
    if ($rLines.Count -ne 1) {
        [Console]::Error.WriteLine("bagc: missing or duplicate reach pass summary for -O${optLevel}; output refused")
        exit 5
    }
    $optReachSum = $rLines[0]
    if ($optLevel -ceq '1' -and ($sLines.Count -ne 0 -or $bLines.Count -ne 0)) {
        [Console]::Error.WriteLine('bagc: unexpected scalar/backend pass summary for -O1; output refused')
        exit 5
    }
    if ($optLevel -ceq '2' -or $optLevel -ceq '3') {
        if ($sLines.Count -ne 1 -or -not ($sLines[0] -cmatch '^opt pass scalar requested 62 executed 62 ')) {
            [Console]::Error.WriteLine("bagc: missing, duplicate, or mismatched scalar pass summary for -O${optLevel}; output refused")
            exit 5
        }
        $optScalarSum = $sLines[0]
    }
    if ($optLevel -ceq '2' -and $bLines.Count -ne 0) {
        [Console]::Error.WriteLine('bagc: unexpected backend pass summary for -O2; output refused')
        exit 5
    }
    if ($optLevel -ceq '3') {
        if ($bLines.Count -ne 1 -or -not ($bLines[0] -cmatch '^opt pass backend mask 2047 ')) {
            [Console]::Error.WriteLine('bagc: missing, duplicate, or mismatched backend pass summary for -O3; output refused')
            exit 5
        }
        $optBackendSum = $bLines[0]
    }
}
if ($cmd -eq 'check') { Write-Output 'ok'; exit 0 }

if ($null -eq $out) {
    $out = [IO.Path]::GetFileNameWithoutExtension([string]$files[0])
    if ($emit -ceq 'header') { $out += '.h' }
    elseif ($emit -ceq 'object') { if ($target -ceq 'x86_64-windows') { $out += '.obj' } else { $out += '.o' } }
    elseif ($target -ceq 'x86_64-windows') { $out += '.exe' }
}
$outFull = Full-Path $out
if ([IO.Directory]::Exists($outFull)) { [Console]::Error.WriteLine("bagc: cannot write ${out}: it is a directory"); exit 5 }
$m = $null
if ($manifest) {
    $m = "{`n  ""target"": ""$target"",`n  ""profile"": ""$profile_"",`n  ""allow"": [" + (($allowLine | ForEach-Object { """$_""" }) -join ', ') + "],`n"
    if ($emit -cne 'exe') {
        $m += "  ""emit"": ""$emit"",`n  ""abi_version"": ""0x000100A2"",`n  ""library"": $(if ($library) { 'true' } else { 'false' }),`n  ""fault_injection"": false,`n"
        if ($null -ne $libPrefix) { $m += "  ""lib_prefix"": ""$libPrefix"",`n" }
        if ($ffiAllow.Count -gt 0) { $m += "  ""ffi_allow"": [" + (($ffiAllow | ForEach-Object { """$_""" }) -join ', ') + "],`n" }
        if ($null -ne $stackBudget) { $m += "  ""host_stack_budget_bytes"": $stackBudget,`n" }
        if ($foreign) { $m += "  ""foreign_effects"": true,`n  ""foreign_effects_disclosure"": ""trusted_foreign_c_unsandboxed"",`n" }
    }
    # The files the command line named, each hashed from the file itself (W3, D-29).
    $rows = @()
    foreach ($p in $files) {
        $rows += "    {""path"": $(Json-Str $p), ""sha256"": ""$(Sha256 ([IO.File]::ReadAllBytes((Full-Path $p))))""}"
    }
    if ($optLevel -ceq '0') { $m += "  ""optimization"": {""level"": ""O0"", ""passes"": []},`n" }
    if ($optLevel -ceq '1') { $m += "  ""optimization"": {""level"": ""O1"", ""passes"": [""reach""], ""summary"": $(Json-Str $optReachSum)},`n" }
    if ($optLevel -ceq '2') { $m += "  ""optimization"": {""level"": ""O2"", ""passes"": [""reach"", ""constfold"", ""prop"", ""cse"", ""dce"", ""cfg""], ""summary"": $(Json-Str $optReachSum), ""scalar_summary"": $(Json-Str $optScalarSum)},`n" }
    if ($optLevel -ceq '3') { $m += "  ""optimization"": {""level"": ""O3"", ""passes"": [""reach"", ""constfold"", ""prop"", ""cse"", ""dce"", ""cfg"", ""compact"", ""regalloc"", ""imm"", ""cmpbr"", ""peep""], ""summary"": $(Json-Str $optReachSum), ""scalar_summary"": $(Json-Str $optScalarSum), ""backend_summary"": $(Json-Str $optBackendSum)},`n" }
    $m += "  ""inputs"": [`n" + ($rows -join ",`n") + "`n  ],`n"
    if ($moduleFiles.Count -gt 0) {
        # With several files the root is their concatenation, which no file holds: its path is null
        # and its hash is the concatenation's.
        $rows = @()
        foreach ($k in ($moduleFiles.Keys | Sort-Object)) {
            $v = $moduleFiles[$k]
            $mp = $v[1]
            if ($null -ne $concat -and $mp -ceq $concat) {
                $rows += "    {""module"": $(Json-Str $v[0]), ""path"": null, ""sha256"": ""$(Sha256 $userSource)""}"
            } else {
                $rows += "    {""module"": $(Json-Str $v[0]), ""path"": $(Json-Str $mp), ""sha256"": ""$(Sha256 ([IO.File]::ReadAllBytes((Full-Path $mp))))""}"
            }
        }
        $m += "  ""modules"": [`n" + ($rows -join ",`n") + "`n  ],`n"
    }
    $m += "  ""source_sha256"": ""$(Sha256 $source)"",`n  ""compiler_sha256"": ""$(Sha256 ([IO.File]::ReadAllBytes($Compiler)))"",`n  ""output_sha256"": ""$(Sha256 $image)"",`n"
    $m += "  ""processes_started"": [""bagc-modules"", ""$CompilerName""],`n  ""c_compiler"": null,`n  ""assembler"": null,`n  ""linker"": null`n}`n"
}
# Both files are written beside their targets first and renamed only when both are complete, so a
# failed build leaves neither a partial image nor a manifest of an image that was not written. An
# existing OUT is left as it was (W3, D-31).
$tmp = $outFull + '.partial'
$mtmp = $outFull + '.manifest.json.partial'
$partials = @($tmp, $mtmp)
try { [IO.File]::WriteAllBytes($tmp, $image) } catch { [Console]::Error.WriteLine("bagc: cannot write $out"); exit 5 }
if ($null -ne $m) {
    try { [IO.File]::WriteAllText($mtmp, $m, (New-Object Text.UTF8Encoding($false))) }
    catch { [Console]::Error.WriteLine("bagc: cannot write $out.manifest.json"); exit 5 }
}
try {
    if ([IO.File]::Exists($outFull)) { [IO.File]::Delete($outFull) }
    [IO.File]::Move($tmp, $outFull)
} catch { [Console]::Error.WriteLine("bagc: cannot write $out"); exit 5 }
$mfull = $outFull + '.manifest.json'
if ($null -ne $m) {
    try {
        if ([IO.File]::Exists($mfull)) { [IO.File]::Delete($mfull) }
        [IO.File]::Move($mtmp, $mfull)
    } catch { [Console]::Error.WriteLine("bagc: cannot write $out.manifest.json"); exit 5 }
} elseif ([IO.File]::Exists($mfull)) {
    try { [IO.File]::Delete($mfull) } catch { }
}
$partials = @()
exit 0
} finally {
    if ($null -ne $concat) { try { [IO.File]::Delete($concat) } catch { } }
    foreach ($p in $partials) { try { if ([IO.File]::Exists($p)) { [IO.File]::Delete($p) } } catch { } }
}
