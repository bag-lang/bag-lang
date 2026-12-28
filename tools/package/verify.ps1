# Verifies an unpacked package with nothing but the package and Windows PowerShell: every
# file's hash, compiler runs, each example's exact result, each diagnostic, the walkthrough's
# commands. Exit status: 0 all passed; 1 otherwise. Prints one line per check.
param([switch]$FailFast)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$bagc = Join-Path $root 'bin\bagc.cmd'
$bagcPs1 = Join-Path $root 'bin\bagc.ps1'
$work = Join-Path ([IO.Path]::GetTempPath()) ("bagverify-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$script:pass = 0; $script:fail = 0; $script:na = 0
function ok($m) { $script:pass++; Write-Output "PASS $m" }
function bad($m, $d) { $script:fail++; Write-Output "FAIL ${m}: $d"; if ($FailFast) { throw 'BAG_VERIFY_FAILFAST' } }

# Under a UTF-8 console code page, .NET Framework's process-input writer sends a byte order mark before the first
# write, so a child would read EF BB BF first. Same code page, no mark. Only changes anything when it is already 65001.
try {
    if ([Console]::InputEncoding.CodePage -eq 65001) { [Console]::InputEncoding = New-Object Text.UTF8Encoding($false) }
} catch { }
function Run-Exe([string]$exe, [string[]]$a, [string]$stdinFile, [string]$cwd) {
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = ($a | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.WorkingDirectory = $cwd
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    try { $p = [Diagnostics.Process]::Start($psi) }
    catch { return @{ code = 5; out = [byte[]]@(); err = $_.Exception.Message } }
    $e = $p.StandardError.ReadToEndAsync()
    $ms = New-Object IO.MemoryStream
    $c = $p.StandardOutput.BaseStream.CopyToAsync($ms)
    try {
        if ($stdinFile) {
            $b = [IO.File]::ReadAllBytes($stdinFile)
            $p.StandardInput.BaseStream.Write($b, 0, $b.Length)
            $p.StandardInput.BaseStream.Flush()
        }
        $p.StandardInput.Close()
    } catch { }
    $c.Wait()
    $p.WaitForExit()
    return @{ code = $p.ExitCode; out = $ms.ToArray(); err = $e.Result }
}

function Same([byte[]]$a, [byte[]]$b) {
    if ($a.Length -ne $b.Length) { return $false }
    for ($i = 0; $i -lt $a.Length; $i++) { if ($a[$i] -ne $b[$i]) { return $false } }
    return $true
}

function Text([byte[]]$b) { return [Text.Encoding]::ASCII.GetString($b) }

function Last-Line([string]$t) {
    $l = $t.Trim() -split "\r?\n"
    return $l[$l.Length - 1]
}

try {
    # 1. hashes
    $sha = [Security.Cryptography.SHA256]::Create()
    $bad = @(); $n = 0
    $sums = [IO.File]::ReadAllLines((Join-Path $root 'SHA256SUMS'))
    $general = Join-Path $root 'bin\bagc-general.exe'
    if ([IO.File]::Exists($general) -and ($sums -cmatch '^[0-9a-f]{64}  bin/bagc-general\.exe$')) {
        ok 'required general compiler is listed in SHA256SUMS'
    } else {
        bad 'required general compiler' 'bin/bagc-general.exe or its SHA256SUMS entry is missing or invalid'
    }
    foreach ($l in $sums) {
        $want = $l.Substring(0, 64); $rel = $l.Substring(66); $n++
        $h = $sha.ComputeHash([IO.File]::ReadAllBytes((Join-Path $root $rel.Replace('/', '\'))))
        $got = ([BitConverter]::ToString($h) -replace '-', '').ToLowerInvariant()
        if ($got -ne $want) { $bad += $rel }
    }
    if ($bad.Count -eq 0) { ok "every file matches SHA256SUMS ($n files)" } else { bad 'SHA256SUMS' ($bad -join ', ') }

    # 2. the wrapper starts
    $r = Run-Exe $bagc @('version') $null $work
    if ($r.code -eq 0) { ok ("bagc version: " + ((Text $r.out) -split "`n")[0]) } else { bad 'bagc version' $r.err }

    # 3. examples
    $ex = Join-Path $root 'examples'
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $ex 'EXPECTED.tsv'))) {
        if ($line -eq '' -or $line.StartsWith('#')) { continue }
        $f = $line -split "`t"
        $id = $f[0]; $sources = $f[1]; $flags = $f[2]; $stdin = $f[3]; $want = [int]$f[4]; $outcome = $f[5]; $stdout = $f[6]; $class = $f[7]
        $d = Join-Path $work $id
        New-Item -ItemType Directory -Path $d | Out-Null
        $a = @('build', '-o', (Join-Path $d 'prog.exe'))
        if ($flags -ne '') { $a += ($flags -split ' ') }
        foreach ($s in ($sources -split ';')) {
            if ($s.StartsWith('LIB/')) { $a += (Join-Path $root ('lib\' + $s.Substring(4).Replace('/', '\'))) } else { $a += (Join-Path $ex $s) }
        }
        $b = Run-Exe $bagc $a $null $work
        if ($b.code -ne 0) { bad "$id build" $b.err; continue }
        $in = if ($stdin -ne '') { Join-Path $ex $stdin } else { $null }
        $r = Run-Exe (Join-Path $d 'prog.exe') @() $in $d
        $got = Last-Line $r.err
        if ($class -eq 'noio') { $got = Last-Line (Text $r.out) }
        elseif ($stdout -ne '') {
            $w = [IO.File]::ReadAllBytes((Join-Path (Join-Path $ex 'expected') $stdout))
            if (-not (Same $r.out $w)) { bad "$id stdout" (Text $r.out); continue }
        }
        if ($r.code -ne $want -or $got -cne $outcome) { bad $id "exit $($r.code), outcome '$got'; wanted exit $want, '$outcome'" } else { ok "${id}: exit $($r.code), $outcome" }
    }

    # 4. diagnostics
    foreach ($p in Get-ChildItem (Join-Path $root 'tests\reject') -Filter *.bag) {
        $code = $p.Name.Split('-')[0]
        $r = Run-Exe $bagc @('check', $p.FullName) $null $work
        if ($r.code -eq 1 -and $r.err -match "error ${code}:") { ok "reject $($p.Name)" } else { bad "reject $($p.Name)" "exit $($r.code): $($r.err)" }
    }
    $count = 0
    $before = $script:fail
    foreach ($l in [IO.File]::ReadAllLines((Join-Path $root 'share\diagnostics.tsv'))) {
        $c = ($l -split "`t")[0]; $count++
        if ($count -eq 1) {
            $r = Run-Exe $bagc @('explain', $c) $null $work
            if ($r.code -ne 0 -or -not (Text $r.out).StartsWith("${c}: ")) { bad "explain $c" $r.err }
        } else {
            $outText = (& $bagcPs1 explain $c 2>&1) -join "`n"
            if ($LASTEXITCODE -ne 0 -or -not $outText.StartsWith("${c}: ")) { bad "explain $c" $outText }
        }
    }
    if ($script:fail -eq $before) { ok "bagc explain knows all $count codes" }

    # 5. the walkthrough
    $nl = New-Object Text.UTF8Encoding($false)
    [IO.File]::WriteAllText((Join-Path $work 'hello.bag'), "fn main() -> i64 {`n    write_stdout(""hello, world\n"");`n    return 0;`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'hello.bag') $null $work
    $x = Run-Exe (Join-Path $work 'hello.exe') @() $null $work
    if ($r.code -eq 0 -and (Text $x.out) -ceq "hello, world`n") { ok 'walkthrough: build and run hello' } else { bad 'walkthrough: hello' "$($r.err) $(Text $x.out)" }
    $r = Run-Exe $bagc @('build', 'hello.bag', '--manifest', '-o', 'h2.exe') $null $work
    if ($r.code -eq 0 -and ([IO.File]::ReadAllText((Join-Path $work 'h2.exe.manifest.json')) -match '"c_compiler": null')) { ok 'walkthrough: --manifest' } else { bad 'walkthrough: --manifest' $r.err }
    $r = Run-Exe $bagc @('build', 'hello.bag', '--target', 'x86_64-linux', '-o', 'h') $null $work
    $b = [IO.File]::ReadAllBytes((Join-Path $work 'h'))
    if ($r.code -eq 0 -and $b[0] -eq 127 -and $b[1] -eq 69) { ok 'walkthrough: cross-compile an ELF' } else { bad 'walkthrough: cross' $r.err }
    [IO.File]::WriteAllText((Join-Path $work 'wrong.bag'), "fn main() -> i64 {`n    write_stdout(123);`n    return 0;`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'wrong.bag') $null $work
    if ($r.code -eq 1 -and $r.err -cmatch 'wrong\.bag:2:18: error T003: type mismatch' -and -not (Test-Path (Join-Path $work 'wrong.exe'))) { ok 'walkthrough: a rejected build names the file, line and code, and leaves no output' } else { bad 'walkthrough: rejected build' "exit $($r.code): $($r.err)" }
    [IO.File]::WriteAllText((Join-Path $work 'a.bag'), "fn main() -> i64 {`n    return 0;`n}`n", $nl)
    [IO.File]::WriteAllText((Join-Path $work 'b.bag'), "fn nope() -> i64 {`n    return x;`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'a.bag', 'b.bag') $null $work
    if ($r.err -cmatch 'b\.bag:2:12: error T001') { ok 'two files: a diagnostic names the right file' } else { bad 'two files' $r.err }
    [void](New-Item -ItemType Directory -Force (Join-Path $work 'mods\geom'))
    [void](New-Item -ItemType Directory -Force (Join-Path $work 'extra'))
    [IO.File]::WriteAllText((Join-Path $work 'mods\main.bag'), "use geom::vec;`nuse more;`nuse util::text;`nfn main() -> i64 {`n    text::print_i64(vec::add(1) + more::two());`n    write_stdout(""\n"");`n    return 0;`n}`n", $nl)
    [IO.File]::WriteAllText((Join-Path $work 'mods\geom\vec.bag'), "fn helper() -> i64 {`n    return 1;`n}`npub fn add(n: i64) -> i64 {`n    return n + helper();`n}`n", $nl)
    [IO.File]::WriteAllText((Join-Path $work 'extra\more.bag'), "pub fn two() -> i64 {`n    return 2;`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'mods\main.bag', '--module-path', 'extra', '--manifest', '-o', 'modprog.exe') $null $work
    $good = $r.code -eq 0
    if ($good) {
        $x = Run-Exe (Join-Path $work 'modprog.exe') @() $null $work
        $good = ([Text.Encoding]::ASCII.GetString($x.out).Trim() -ceq '4') -and ([IO.File]::ReadAllText((Join-Path $work 'modprog.exe.manifest.json')) -cmatch '"module": "geom::vec"')
    }
    if ($good) { ok 'modules: a program in three files and lib/ builds and runs' } else { bad 'modules' $r.err }
    $r = Run-Exe $bagc @('build', 'mods\main.bag') $null $work
    if ($r.code -eq 1 -and $r.err -cmatch 'mods\\main\.bag:2:5: error M001') { ok 'modules: a missing module is M001' } else { bad 'modules M001' $r.err }
    [IO.File]::WriteAllText((Join-Path $work 'mods\geom\vec.bag'), "pub fn add(n: i64) -> i64 {`n    return n + nope();`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'mods\main.bag', '--module-path', 'extra') $null $work
    if ($r.code -eq 1 -and $r.err -cmatch 'geom[\\/]vec\.bag:2:16: error T001') { ok 'modules: a diagnostic in a module names its file' } else { bad 'modules diagnostic' $r.err }
    [IO.File]::WriteAllText((Join-Path $work 'clash.bag'), "enum Key { A }`nfn main() -> i64 {`n    return 0;`n}`n", $nl)
    $r = Run-Exe $bagc @('build', 'clash.bag', '--allow', 'window') $null $work
    if ($r.err -cmatch 'lib\\sys\\window\.bag:\d+:\d+: error T002') { ok "a clash with a library is reported in the library's file" } else { bad 'library clash' $r.err }
    $r = Run-Exe $bagc @('build') $null $work
    if ($r.code -eq 2) { ok 'no file: usage, exit 2' } else { bad 'usage' $r.code }
    $r = Run-Exe $bagc @('build', 'C:\no\such\file.bag') $null $work
    if ($r.code -eq 2) { ok 'an unreadable file: exit 2' } else { bad 'unreadable' $r.code }
    $r = Run-Exe $bagc @('build', 'a.bag', '--allow', 'nonsense') $null $work
    if ($r.code -eq 2) { ok 'an unknown service: exit 2' } else { bad 'unknown service' $r.code }
    # The language server: one session, by the command an editor would run.
    $frames = ''
    foreach ($m in @('{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}',
                     '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///t.bag","languageId":"bag","version":1,"text":"fn main() -> i64 {\n    return nope;\n}\n"}}}',
                     '{"jsonrpc":"2.0","id":2,"method":"shutdown"}',
                     '{"jsonrpc":"2.0","method":"exit"}')) {
        $frames += "Content-Length: $($m.Length)`r`n`r`n$m"
    }
    [IO.File]::WriteAllText((Join-Path $work 'lsp.in'), $frames, $nl)
    $r = Run-Exe $bagc @('lsp') (Join-Path $work 'lsp.in') $work
    $t = Text $r.out
    if ($r.code -eq 0 -and $t -cmatch '"positionEncoding"' -and $t -cmatch '"line":1,"character":11' -and $t -cmatch '"code":"T001"' -and $t -cmatch '"id":2,"result":null') {
        ok 'language server: a session reports T001 at the right place, and shuts down'
    } else { bad 'language server' "exit $($r.code): $t" }
}
catch {
    if ($_.Exception.Message -ne 'BAG_VERIFY_FAILFAST') { throw }
}
finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
Write-Output ''
Write-Output "verify: $($script:pass) passed, $($script:fail) failed, $($script:na) not run"
if ($script:fail -ne 0) { exit 1 }
exit 0
