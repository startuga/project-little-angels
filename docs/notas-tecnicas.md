# Notas técnicas

Como funciona cada parte do projeto, e porque foi feita assim. A apresentação está no [README](../README.pt.md). Dentro do código o projeto
chama-se `b2recomp`.

## Partes
* `src/common/` — Tipos base, utilitários binários e descompressor LZ4.
* `src/loader/` — Parser `NSO0`, cabeçalho `MOD0`, ELF64 dinâmico (`.dynsym`, `.rela.*`, `.init_array`) e DWARF `.eh_frame_hdr`/`.eh_frame`.
* `src/aarch64/` — Descodificador e classificador AArch64 (ARMv8.0-A).
* `src/recomp/` — Tradução das instruções para C++ e a lista das alterações ao jogo.
* `src/hle/`, `src/runtime/` — As funções da consola (`nnSdk`), a memória e o estado do processador.
* `src/gfx/` — Dos gráficos da consola (NVN) para Vulkan.
* `src/tools/b2_analyze/` — Ferramenta CLI de reconhecimento binário para inspecionar o `ExeFS` extraído pelo utilizador.

## Build (Clang + Ninja)
```powershell
cmake --preset clang-release
cmake --build --preset clang-release
ctest --test-dir build/clang-release --output-on-failure
```

## Alterações ao jogo
O jogo é traduzido instrução a instrução, tal como é. As poucas alterações estão em `src/recomp/game_patches.cpp`, cada uma
presa ao endereço e à instrução que o jogo lá tem, e só fazem alguma coisa quando o jogador escolhe a opção respetiva
ou mexe o rato (`src/runtime/game_options.hpp`). Depois de mudar essa lista é preciso traduzir outra vez:
```powershell
build/mingw-release/b2_recomp.exe <main da v1.2.0> generated --shards 96
```

## Desempenho
Quem limita os fps é quase sempre a linha principal do jogo, no processador. Três coisas tornam-na mais rápida:
- cada função traduzida guarda o sítio onde começa a memória do jogo e sabe que os registos não estão nela (`emit_function_cpp` em
  `src/recomp/lifter.cpp`); sem isso o compilador lia tudo outra vez depois de cada escrita;
- PGO: `profile/game.profdata` diz ao compilador o que o jogo e o nosso código mais fazem. Tem só nomes de funções (`sub_` e um endereço) e contagens;
- LTO (thin), só no programa do jogo, que é compilado no computador de cada pessoa (`src/install/game_build.cpp`).

Medidas em cinco sítios sem limite de fps, num Ryzen 9 5900X: cerca de 10 % menos tempo por imagem, e o mesmo com 4 ou com 2 núcleos. `-O3`,
AVX2 e `-march=native` não deram nada que se medisse. `-ffp-contract=off` tem de ficar e `-ffast-math` não pode entrar: mudavam os resultados das
contas do jogo.

Código novo ou mudado só fica sem perfil, e o compilador trata-o como trataria sem ele. Depois de uma mudança em `src/recomp/lifter.cpp` que toque em
todas as funções, vale a pena fazer outro perfil: compilar o jogo que toma nota, jogar em sítios diferentes (F6 leva a qualquer um) e sair dele.
```powershell
cmake --preset mingw-release -B build/profile -DB2_BUILD_GENERATED=ON -DB2_RECORD_PROFILE=ON
cmake --build build/profile --target b2_runner
build/profile/b2_runner.exe --config "C:\pasta do jogo instalado\b2recomp.ini"
../ferramentas/llvm-mingw-20261215-ucrt-x86_64/bin/llvm-profdata.exe merge -sparse -o profile/game.profdata default_*.profraw
cmake --build --preset mingw-release --clean-first
```
O ficheiro `default_….profraw` fica na pasta de onde se abriu o jogo. Jogar mais vezes soma ao que lá está, por isso apaga-se antes de começar de novo.

## Controlos
| Ação | Teclado e rato | Botão da Switch |
|---|---|---|
| Andar, devagar | W A S D, com Ctrl | manípulo esquerdo |
| Câmara, repor | rato ou Home End Delete PageDown, Insert | manípulo direito, carregar nele |
| Murro, pontapé | botão esquerdo, botão direito ou Shift direito | X, A |
| Saltar, disparar ou agir | Espaço, E ou botão do meio | B, Y |
| Esquivar, mirar | Shift esquerdo, Alt | ZR, ZL |
| Trocar de armas, Umbran Climax | `,` ou `.`, Q | R, L |
| Murro e pontapé juntos | R | X + A |
| Mudar a gravidade | F | carregar no manípulo esquerdo |
| Objetos | 1 2 3 4 ou setas | cruz |
| Livro, pausa | Tab, Esc | −, + |
| Menu das opções | F5 | os dois manípulos carregados ao mesmo tempo, ou o painel tátil de um comando de PlayStation |
| Menu dos cheats | F6 | △, Y ou X (o botão de cima) no menu das opções |

Nos menus o botão esquerdo é OK, o direito volta atrás e R é só X. O rato fica preso ao jogo (F1 solta-o): logo ao abrir se ocupa o
monitor todo, com o primeiro clique se é uma janela. A câmara roda exatamente o que o rato anda, sem passar pelo manípulo, que tem
velocidade máxima, zona morta e suavização (`turn_with_mouse` e `follow_mouse` em `src/runtime/game_options.cpp`); por isso
o "Camera Speed" do jogo só serve para o comando, e o rato tem o seu Mouse Speed. Com vários comandos ligados joga o último em que se mexeu.

## Menus dentro do jogo
F5 abre por cima do jogo as mesmas opções do launcher (`src/menu`), com o jogo, o relógio e o som parados. O que se muda vê-se logo
no mesmo instante, porque a última imagem é desenhada outra vez a partir das ordens que o jogo já tinha dado (`redraw` em
`src/gfx/nvn_vulkan.cpp`). As imagens que ela lê e que já vinham de trás são guardadas quando o menu abre e repostas antes de cada
vez; assim, voltar à opção anterior devolve a mesma imagem. As opções que o código do jogo lê (Field of View, Object Distance,
Shadow Distance, Shadow Culling, Aspect Ratio e Button Icons) precisam de duas ou três imagens novas, e o jogo anda esses passos sem som.
Os ícones que já estavam no ecrã são procurados outra vez pela função do próprio jogo (`find_signs_again` em
`src/runtime/button_signs.cpp`). Texture Decoding vale para as texturas que o jogo ainda vai carregar.

O que se escolhe fica no `b2recomp.ini` ao fechar o menu. Os upscalers cujo ficheiro já estava na pasta quando o jogo abriu ligam-se,
trocam-se e desligam-se logo; o da NVIDIA demora cerca de três segundos na primeira vez. Só Language e Sound Output mudam da próxima vez
que o jogo abre, porque ele só pergunta por elas ao arrancar, e o menu di-lo.

F6 abre o dos cheats, da mesma classe (`GameMenu`). Não se guardam nas opções e estão desligados sempre que o jogo abre. O jogo pergunta por
eles em `src/runtime/cheats.cpp`, chamado de `src/recomp/game_patches.cpp`:
- Invincible: um ataque que chega à personagem é ignorado só depois do que ela pode fazer contra ele, para o Witch Time continuar a disparar;
- Infinite Health: o jogo julga que ela acabou de ser atingida, e por isso nada lhe tira vida, mas continua a reagir;
- Infinite Magic: enche com a função do próprio jogo, menos durante o Umbran Climax, que acaba quando a magia acaba;
- Infinite Jumps: a conta dos saltos no ar nunca passa de um, e por isso o seguinte é sempre o que tem as asas;
- Halos: só os que se apanham, não os prémios.

O separador Chapters lê a lista dos pontos da memória do jogo: aqueles de onde ele sabe continuar, e o primeiro de cada capítulo. Os nomes que
lá estão são os de quem fez o jogo (`P216_BTL01_END`), e `src/menu/chapters.cpp` torna-os legíveis. Ir para um deles usa a mesma função que os
menus do jogo, que grava ao chegar. Antes do primeiro cheat ou do primeiro salto de cada vez que o jogo abre, o save é copiado
(`fs_copy_savedata`); ficam as últimas dez cópias.

## Instalador e launcher
```powershell
cmake --build --preset mingw-release --target b2_package
```
Cria `build/mingw-release/b2recomp-setup`, a pasta para dar a outras pessoas: o `Project Little Angels.exe`, as nossas bibliotecas já
compiladas e a parte necessária do llvm-mingw. Não leva nada do jogo. Cada pessoa usa os seus próprios `.xci`, atualização
v1.2.0 (`.nsp`) e `prod.keys`; o jogo é traduzido e compilado no computador dela.

O `Project Little Angels.exe` instala o jogo, muda as opções (`b2recomp.ini`) e abre-o. Na pasta do jogo fica uma cópia dele, já sem a
parte de instalar, e o que o jogo escreve na consola vai para `b2recomp.log`. A interface segue o estilo dos menus do jogo,
mas é toda desenhada em código (`src/menu/canvas.cpp`, com Direct2D): não usa imagens nem letras do jogo. Os sons
também são calculados (`src/tools/b2_launcher/synth.cpp`) e nenhum vem do jogo. As opções estão em duas páginas: GAME, as do jogo, em
separadores (Display, Graphics, Shadows, HDR, Interface, Sound e Controls; mudam-se com Q e E, L1 e R1 ou o rato), e
LAUNCHER, onde se desligam o som de fundo, os sons de escolher, as bordas da janela (que depois se arrasta por qualquer sítio
livre) e o log, inteiro ou por partes, e se cria ou tira um atalho no ambiente de trabalho, que abre a cópia do launcher que
está com o jogo. O volume, no separador Sound, serve para os dois. A saída de som (Sound Output) escolhe as colunas para que o
próprio jogo mistura o som: 5.1, como na consola, ou mono, estéreo, 2.1, 4.0, 7.1 ou as que o Windows tiver. A lista das opções e o
separador de cada uma estão em `src/platform/options.cpp`, que serve para o launcher e para o menu dentro do jogo.

Texture Quality trata das texturas do mundo e das personagens, feitas também para 1280x720. Enhanced desenha com um filtro mais
nítido as que aparecem maiores do que são, por isso nota-se sobretudo perto da câmara e com uma Internal Resolution acima da
original. É uma função dos shaders (`ensure_sharper_filter` em `src/gfx/maxwell_shader.cpp`): não gasta memória nem muda as
texturas. Só entra na primeira textura de cada material, que no jogo é sempre a da pintura; ficam como estão o relevo (normal
maps), a luz já calculada (light maps), as sombras, as máscaras, o fumo e as faíscas.

Shadow Patches trata de manchas escuras que piscam em alguns telhados, velas e barcos quando a câmara se mexe. Já vêm do jogo, e na
consola também se veem: os shaders procuram as sombras em quatro pontos à volta de cada um e só dão uma margem fixa, que não chega
nas superfícies quase paralelas à luz do sol, e elas fazem sombra em si próprias. Com Fixed, cada um desses pontos passa a contar
com a inclinação da própria superfície (`ensure_own_shadow` em `src/gfx/maxwell_shader.cpp`). As sombras que umas coisas fazem nas
outras ficam como estavam, porque a imagem das sombras não muda.

Shadow Culling trata das sombras dos objetos que desaparecem todas ao mesmo tempo conforme a posição da câmara. Alguns lugares,
como a praça de Noatun, têm áreas, que são caixas invisíveis, e o jogo tira a sombra aos objetos de uma área quando a câmara não está
nela. A câmara também sai pelo topo da caixa, por exemplo quando olha para baixo com a personagem em cima de alguma coisa, e então
desaparecem sombras que estão à vista. Com Off, todos os objetos ficam com a sua (`shadow_from_outside`, em
`src/runtime/game_options.hpp`). O jogo tem mais que desenhar quando a câmara está fora da área.

Ambient Occlusion junta a sombra suave que há nos cantos, nas dobras e onde as coisas se tocam. O jogo só a tem onde vem pintada nas
texturas. Com XeGTAO ou GTVBAO é calculada em cada imagem, na placa gráfica, a partir da profundidade que o jogo desenha antes das
cores (`src/gfx/ambient_occlusion.cpp` e `src/gfx/shaders/ambient_occlusion.comp`), e os shaders dos materiais tiram essa parte da luz
antes de juntarem a névoa (`find_shade` em `src/gfx/maxwell_shader.cpp`), por isso não escurece a névoa, o fumo, as faíscas nem o HUD.
XeGTAO é uma tradução do código da Intel (licença MIT, em `licenses/XeGTAO.txt`). GTVBAO foi escrito para este projeto a partir do
artigo de Therrien et al. de 2023, que dá uma espessura às coisas: atrás de grades e cabelos passa mais luz, e a placa gráfica precisa
de mais do dobro do tempo. Acima de 2160 linhas a sombra é calculada com metade dos pontos de cada lado.

Upscaler usa o NVIDIA DLSS, o AMD FSR ou o Intel XeSS, que juntam as últimas imagens da cena 3D numa só, com as bordas mais suaves. A
Internal Resolution continua a ser o tamanho da imagem acabada, onde ficam o HUD e os menus; Upscaler Quality diz quantas vezes mais
pequena é a cena (Native AA, do mesmo tamanho, até Ultra Performance, 3 vezes mais pequena de cada lado). Os ficheiros são da NVIDIA, da
AMD e da Intel e não vêm com o programa: o launcher pergunta, mostra a licença e descarrega o que for escolhido, do repositório oficial e
sempre da mesma versão, para a pasta `upscalers` ao lado do `b2recomp.ini`. Só o guarda se o SHA-256 for o esperado
(`src/platform/upscaler_files.hpp` e `src/install/download.cpp`), e também o apaga. Sem o ficheiro, ou numa placa que não sirva, o jogo
corre como com Off e diz porquê no log. O DLSS só dá em placas RTX; o FSR 4 só em algumas Radeon RX, e nas outras o mesmo ficheiro usa o
FSR 3.1; o FSR e o XeSS precisam do Microsoft Visual C++ Redistributable.

DLSS Model escolhe com que modelo o DLSS faz a imagem (a NVIDIA chama-lhes "render presets"). Automatic deixa a escolha à NVIDIA: K,
mas M com Performance e L com Ultra Performance. L e M são mais nítidos com a câmara a andar e demoram mais: numa RTX 4090, com Quality,
J e K levam 1,0 ms por imagem a 3840x2160 e 3,6 a 7680x4320, M 1,9 e 7,7, e L 2,3 e 9,8. Nas RTX 20 e 30 a diferença é maior, segundo a
NVIDIA. Os modelos E e F, que ela já não aconselha, não estão na lista.

O jogo não tem nada disto, por isso cada imagem é desenhada com um pequeno deslocamento, e um passo a mais escreve quanto se mexeu cada
ponto desde a imagem anterior, com os valores que o jogo deu a cada objeto nas duas (`src/gfx/scene_upscaler.cpp`, a parte `motion` de
`src/gfx/maxwell_shader.cpp` e `src/gfx/picture_motion.cpp`). O fumo, o fogo e as faíscas não têm esse movimento. As três bibliotecas
estão atrás da mesma interface, em `src/gfx/upscaler.cpp`; do FSR usam-se os cabeçalhos da AMD (licença MIT, em `third_party/fidelityfx` e
`licenses/FidelityFX.txt`), e do DLSS e do XeSS, que têm licenças próprias, só declarações escritas para este projeto. A cena deste jogo é
leve, e o próprio upscaler demora: numa RTX 4090 a 7680x4320 a placa gráfica passou de 4,7 ms por imagem para 7,6 (FSR), 9,3 (DLSS) e 10,0 ms
(XeSS) com Quality. Serve para a imagem, não para ter mais fps numa placa dessas; em placas mais lentas não foi medido.

HUD Quality trata da barra de vida, dos ícones, dos menus e das letras, que o jogo tem desenhados para 1280x720. Smooth tira os
quadrados aos que o jogo mostra sem suavizar. Enhanced também amplia essas imagens e volta a desenhar-lhes os contornos, na placa
gráfica, quando cada uma aparece pela primeira vez (`src/gfx/larger_pictures.cpp` e `src/gfx/shaders/larger_picture.comp`); só
conta com uma Internal Resolution acima da original.

Button Icons escolhe os botões que o jogo mostra nos textos, nos menus e nos combates: os da Switch (Original), teclas e rato, os de um
comando PlayStation ou os de um comando Xbox. Auto muda sozinho para os daquilo em que se mexeu por último. O jogo tem os seus botões
todos numa só imagem, e a placa gráfica fica com uma cópia maior dela para cada conjunto, com os botões novos por cima
(`src/gfx/button_pictures.cpp`). Estes são desenhados com linhas e curvas em `src/gfx/button_icons.cpp`, por isso não vem nenhuma imagem
com o programa. Os botões vão pelo lugar que têm no comando: o A do jogo é o da direita, que é o B de um Xbox e o círculo de uma
PlayStation. O rato faz nos menus coisas diferentes das que faz nos combates, e `src/runtime/button_signs.cpp` distingue os dois casos.

HDR deixa o que brilha ficar mais claro do que o branco, num ecrã com HDR ligado nas definições do Windows. O jogo soma a luz e o
brilho à volta dela e corta o resultado no branco; com HDR10 ou scRGB a imagem acabada é guardada em vírgula flutuante e esse corte
não se faz. O que está abaixo do branco fica igual. As duas só diferem na maneira de entregar a imagem ao Windows, e se uma faltar o
jogo usa a outra. O brilho máximo e o do branco vêm do Windows, ou escolhem-se, e o HUD pode ter um branco diferente do da imagem. O
que passa do máximo do ecrã é comprimido com a curva da ITU-R BT.2408, todas as cores por igual para não mudarem de tom. As contas
estão em `src/gfx/window_output.cpp` e `src/gfx/shaders/window_output.frag`, e `b2_gfx_tests` lê de volta o que sai delas.

Em alguns vídeos o jogo copia a imagem acabada para imagens de 8 bits, para lhe suavizar os contornos ou para a mostrar dentro de um
relógio, e a luz acima do branco perdia-se nessa volta. O que ele faz com as cópias é feito também numa imagem em vírgula flutuante, e é
dessa que a imagem volta à janela (`light_picture` em `src/gfx/nvn_vulkan.cpp`). Nos do relógio há uma segunda (`held_picture`), porque o
jogo continua a mostrar o fim de um plano por cima do seguinte. Só são reservadas quando são precisas pela primeira vez, e ocupam 265 MB
cada uma a 7680x4320.

HDR Highlights com More Detail faz o mesmo à cena 3D, que o jogo corta no branco antes de lhe juntar o brilho à volta: o sol, o fogo e
os reflexos passam a ter formas lá dentro. O brilho à volta e a exposição automática leem uma cópia cortada, para ficarem como na
consola, e a curva de cor do jogo recebe a cena cortada e devolve-lhe no fim a luz que faltava (`cut_scene` em
`src/gfx/maxwell_shader.cpp`). Gasta mais memória da placa gráfica (cerca de 1,5 GB a 7680x4320) e mais tempo dela (a essa resolução,
1,4 a 2,1 ms por imagem numa RTX 4090).

Texture Decoding escolhe quem descodifica as texturas ASTC, que quase nenhuma placa gráfica de PC lê: CPU
(`src/gfx/astc_decoder.cpp`) ou GPU (`src/gfx/texture_decoder.cpp` e `src/gfx/shaders/astc_decoder.comp`). Os pixels são os
mesmos, e `b2_gfx_tests` compara-os. Com GPU o ecrã preto à entrada de cada zona dura menos, sobretudo se o CPU tiver poucos
núcleos.

Depois de mudar um shader dessa pasta, `cmake -P cmake/shaders.cmake` volta a escrever o `.inc` que entra na compilação; só isso
precisa do Vulkan SDK.

Com uma versão nova da pasta, REBUILD traduz e compila outra vez o jogo já instalado, a partir dos ficheiros que o INSTALL lá
deixou: não pede os dumps, e os saves e as opções ficam. O launcher sabe onde está o jogo por `%APPDATA%\b2recomp\installed_to.txt`;
sem esse ficheiro pergunta pela pasta.
