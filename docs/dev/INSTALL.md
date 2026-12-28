# Installing Bag-Lang (Relocatable Archive)

Bag-Lang `0.1.0-experimental` is distributed as relocatable `.zip` (Windows x86-64) and `.tar.gz` (Linux x86-64) archives. No administrator privileges, installer, C compiler, or Python installation is required for normal compilation or LSP use.

> [!NOTE]
> `NOTICE.txt` in the archive says what you may do with it. The programs are not signed, so Windows may show a SmartScreen warning when you start them.

## 1. Verify Archive Checksum

**Windows (PowerShell):**
```powershell
Get-FileHash .\bag-lang-dev-<version>-windows-x64.zip -Algorithm SHA256
# Compare against SHA256SUMS
```

**Linux:**
```bash
sha256sum -c --ignore-missing SHA256SUMS
```

*(SHA-256 verification confirms archive integrity, not cryptographic publisher authenticity.)*

## 2. Extract Without Admin Rights

**Windows:**
```powershell
Expand-Archive .\bag-lang-dev-<version>-windows-x64.zip -DestinationPath $HOME\bag-lang
cd $HOME\bag-lang\bag-lang-dev-<version>-windows-x64
```

**Linux:**
```bash
mkdir -p "$HOME/bag-lang"
tar -xzf bag-lang-dev-<version>-linux-x64.tar.gz -C "$HOME/bag-lang"
cd "$HOME/bag-lang/bag-lang-dev-<version>-linux-x64"
```

Paths containing spaces are supported. You may optionally add `<extracted>\bin` to your user `PATH` or invoke `bin/bagc` / `bin\bagc.cmd` directly.

## 3. Self-Verify the Extracted Package

```powershell
# Windows
powershell -NoProfile -ExecutionPolicy Bypass -File tests\verify.ps1
```

```bash
# Linux
sh tests/verify.sh
```

## 4. Upgrading and Rolling Back

- **Upgrade:** Extract the new archive into a new directory alongside the previous one.
- **Rollback:** Point your `PATH` or invocations back to the previous directory. There is no registry entry, global state, or background updater.
