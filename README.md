# b2recomp (Clean-Room C++20)

Recompilador estático *clean-room* em C++20 para **Bayonetta 2 (Nintendo Switch v1.2.0 → Windows PC)**.

> Este repositório contém apenas código original (loader NSO0/MOD0, analisador/lifter AArch64, runtime HLE `nnSdk` e ponte `NVN → Vulkan`). Nenhum ativo do jogo, binário proprietário ou chave criptográfica é distribuído.

## Arquitetura Modular
* `src/common/` — Tipos base, utilitários binários e descompressor LZ4 *clean-room*.
* `src/loader/` — Parser `NSO0`, cabeçalho `MOD0`, ELF64 dinâmico (`.dynsym`, `.rela.*`, `.init_array`) e DWARF `.eh_frame_hdr`/`.eh_frame`.
* `src/aarch64/` — Decodificador e classificador AArch64 (ARMv8.0-A) + futuro lifter para C/C++.
* `src/tools/b2_analyze/` — Ferramenta CLI de reconhecimento binário para inspecionar o `ExeFS` extraído pelo usuário.

## Build (Clang + Ninja)
```powershell
cmake --preset clang-release
cmake --build --preset clang-release
ctest --test-dir build/clang-release --output-on-failure
```
