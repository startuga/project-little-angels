<div align="center">

# Project Little Angels

**Uma versão nativa e não oficial do Bayonetta 2 da Nintendo Switch para Windows, feita por recompilação estática.**

[English](README.md) · Português

[![Build](https://github.com/startuga/project-little-angels/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/startuga/project-little-angels/actions/workflows/build.yml)
![Windows 10 e 11](https://img.shields.io/badge/Windows-10_%7C_11-1b6fb3)
![C++20](https://img.shields.io/badge/C%2B%2B-20-1b6fb3)
![Vulkan 1.3](https://img.shields.io/badge/Vulkan-1.3-1b6fb3)
[![Licença: GPL-3.0](https://img.shields.io/badge/Licen%C3%A7a-GPL--3.0-1b6fb3)](LICENSE)

<img src="docs/images/menu.png" width="820" alt="Menu principal do launcher: Play, Options e Quit">

</div>

> [!IMPORTANT]
> **Não há nada do jogo neste repositório**: nem código, nem imagens, nem sons, nem chaves. É preciso ter uma cópia própria do jogo,
> tirada do teu cartucho e da tua consola. Não perguntes aqui onde arranjar uma.

## O que é

O programa traduz o código do jogo (versão 1.2.0) do processador da Switch para C++, instrução a instrução, e compila-o para Windows no
teu próprio PC. O processador da consola não é emulado: o que corre no fim é um programa normal do Windows. À volta do código traduzido
há um runtime novo, que faz o que a consola fazia:

- as funções do sistema da consola, para ficheiros, threads, som e comandos;
- os gráficos, dos da consola para Vulkan, com os shaders do jogo traduzidos para SPIR-V;
- um launcher que instala o jogo, muda as opções e o abre.

De origem, o jogo vê-se e joga-se como na consola. **Cada melhoria é uma opção que se pode desligar.**

## O que oferece

| | |
|---|---|
| **Imagem** | Resolução interna de 720p a 8K · 21:9 e até 32:9 · campo de visão de 50° a 70° · filtro anisotrópico até 16x |
| **Fluidez** | Mais de 60 fps, até sem limite, com o jogo sempre à sua velocidade · vídeos a 60 fps em vez de 30 |
| **Upscalers** | NVIDIA DLSS (com escolha do modelo), AMD FSR e Intel XeSS, de Native AA a Ultra Performance |
| **HDR** | HDR10 e scRGB, com brilho separado para a imagem e o HUD, e detalhe acima do branco na cena 3D |
| **Sombras e luz** | Sombras até 8 vezes maiores e 4 vezes mais longe · oclusão ambiente com XeGTAO ou GTVBAO · correções para sombras que piscam ou desaparecem |
| **Texturas e HUD** | Um filtro mais nítido para as texturas ao perto · contornos do HUD desenhados outra vez para resoluções altas · texturas ASTC descodificadas pelo CPU ou pela placa gráfica |
| **Controlos** | Teclado e rato com câmara exata, comandos PlayStation, Xbox e Switch · o jogo mostra os botões daquilo que estás a usar |
| **Som** | De mono a 7.1, misturado pelo próprio jogo para essas colunas |

As mesmas opções estão no launcher e num menu por cima do jogo (**F5**), onde cada mudança se vê logo.

**F6** abre um segundo menu, com cheats (Invincible, Infinite Health, Infinite Magic, Infinite Jumps e halos a valer até 4 vezes mais) e com
todos os capítulos, para ir a qualquer um dos seus 240 pontos de partida enquanto jogas. Os cheats estão sempre desligados quando o jogo
abre. Antes do primeiro, ou antes de ires para outro sítio, o save é copiado para `savedata before cheats`, ao lado de `savedata` na pasta
do jogo: para voltar atrás, fecha o jogo e põe os ficheiros dessa cópia outra vez em `savedata`.

<div align="center">
<table>
<tr>
<td><img src="docs/images/graphics.png" width="560" alt="Página Graphics do launcher, com as opções do upscaler"></td>
<td><img src="docs/images/in-game-menu.png" width="290" alt="As mesmas opções no menu dentro do jogo"></td>
</tr>
<tr>
<td align="center">Opções no launcher</td>
<td align="center">Menu dentro do jogo (F5)</td>
</tr>
</table>
<table>
<tr><td><img src="docs/images/cheat-menu.png" width="580" alt="As duas páginas do segundo menu: os cheats, e os pontos de um capítulo"></td></tr>
<tr><td align="center">Cheats e capítulos (F6)</td></tr>
</table>
</div>

## Estado do projeto

O jogo corre e joga-se. Um jogador automático passou por 240 lugares de todos os capítulos sem o jogo fechar, mas só cerca de 25
segundos em cada um. Não é o mesmo que alguém jogar do princípio ao fim, por isso diz o que encontrares.

Foi desenvolvido num só PC, com uma NVIDIA RTX 4090 e um comando DualShock 4. **Placas AMD e Intel, placas NVIDIA mais antigas, outros
comandos e o Windows 10 ainda não foram testados**, e são essas as informações que mais ajudam.

## O que é preciso

- Windows 10 ou 11 de 64 bits
- um processador com FMA3 (Intel Core desde 2013, AMD desde 2012)
- uma placa gráfica com Vulkan 1.3 e o driver mais recente
- 16 GB livres no disco
- as tuas próprias cópias do cartucho (`.xci`) e da atualização v1.2.0 (`.nsp`), e as chaves da tua consola (`prod.keys`)

## Instalar

**[Descarrega a versão mais recente](https://github.com/startuga/project-little-angels/releases/download/latest-build/Project-Little-Angels.zip)**,
que o GitHub cria a partir de cada commit novo. Passou nos testes automáticos, mas ainda ninguém a jogou, por isso pode ter defeitos. Ou
[compila tu o pacote](#compilar). Depois:

1. Descompacta-o, abre o `Project Little Angels.exe` e escolhe **INSTALL**. O programa não está assinado, por isso o Windows pode dizer que
   não sabe quem o fez.
2. Escolhe os teus três ficheiros e uma pasta. Também se podem arrastar para a janela.
3. Espera enquanto o jogo é extraído, traduzido e compilado. É tudo feito no teu PC.
4. Escolhe **PLAY**. A partir daí, o launcher que fica na pasta do jogo faz o mesmo.

Com uma versão nova do pacote, **REBUILD** atualiza o jogo instalado sem pedir os ficheiros outra vez. Os saves e as opções ficam.

Os pacotes dos commits anteriores ficam 90 dias no
[Actions](https://github.com/startuga/project-little-angels/actions/workflows/build.yml): abre uma execução e procura Artifacts (é preciso
uma conta do GitHub). Quando contares um defeito, diz a versão. Está em baixo no launcher e no princípio do `b2recomp.log`.

## Compilar

É preciso o [CMake](https://cmake.org) 3.24 ou mais recente, o [Ninja](https://ninja-build.org), o Git e o
[llvm-mingw 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) (`llvm-mingw-20261215-ucrt-x86_64.zip`).
Descompacta-o numa pasta chamada `ferramentas`, ao lado da do repositório:

```
uma pasta/
├── ferramentas/llvm-mingw-20261215-ucrt-x86_64/bin/…
└── project-little-angels/
```

Depois, na pasta do repositório:

```powershell
cmake --preset mingw-release
cmake --build --preset mingw-release
ctest --test-dir build/mingw-release --output-on-failure
cmake --build --preset mingw-release --target b2_package
```

O primeiro comando descarrega o SDL 3, o volk e os cabeçalhos do Vulkan. O último cria `build/mingw-release/b2recomp-setup`, com o
launcher e tudo o que ele precisa para instalar o jogo. O preset `clang-release` compila o mesmo código com o Clang do LLVM e o Windows
SDK, o que dá jeito para desenvolver. O GitHub compila os dois e corre todos os testes depois de cada alteração.

## Onde estão as coisas

| Pasta | O que tem |
|---|---|
| `src/loader`, `src/analysis`, `src/aarch64` | Leitura do programa do jogo e das suas instruções |
| `src/recomp` | A tradução para C++ e a lista das poucas alterações ao jogo |
| `src/runtime`, `src/hle` | Aquilo em que o jogo traduzido corre: estado do processador, memória e funções da consola |
| `src/gfx` | Gráficos: ordens e shaders da consola para Vulkan, HDR, upscalers, oclusão ambiente |
| `src/platform`, `src/menu` | Janela, comandos, som, ficheiro das opções e os menus |
| `src/install`, `src/tools` | Instalador, launcher e ferramentas de linha de comandos |
| `profile` | O que o programa mais faz enquanto se joga, só em contagens, para o compilador tornar isso mais rápido |
| `tests` | Testes automáticos. Não precisam do jogo |

As [notas técnicas](docs/notas-tecnicas.md) explicam como funciona cada opção e porque foi feita assim.

## Licença e créditos

O código deste projeto está sob a [GNU General Public License v3.0](LICENSE). O que é de outros mantém a sua licença:

- [XeGTAO](https://github.com/GameTechDev/XeGTAO) da Intel, passado para GLSL (MIT, [texto](licenses/XeGTAO.txt))
- cabeçalhos do [FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) da AMD (MIT, [texto](licenses/FidelityFX.txt))
- [SDL 3](https://github.com/libsdl-org/SDL), [volk](https://github.com/zeux/volk) e
  [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), descarregados ao compilar

Os ficheiros do DLSS, do FSR e do XeSS são da NVIDIA, da AMD e da Intel e não vêm incluídos. O launcher descarrega o que escolheres do
repositório oficial, depois de te mostrar a licença.

Este projeto é feito por fãs. Não tem ligação à Nintendo, à PlatinumGames nem à SEGA, nem o apoio delas. Bayonetta e as outras marcas
são dos seus donos.
