<div align="center">

<img src="docs/assets/psp-native-banner.webp" alt="psp-native — arte conceitual do PlayStation Portable com AOT e XMB original" width="100%" />

</div>

<sub>Arte conceitual, não uma captura do psp-native. A XMB/VSH original continua sendo uma meta; veja o estado real da implementação abaixo.</sub>

# psp-native

**Software original do PlayStation Portable por recompilação estática antecipada.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Arquitetura](docs/architecture.md) · [Auditoria](docs/reference-audit.md) · [Validação](docs/testing.md) · [Licenças](THIRD_PARTY_NOTICES.md)

Projeto de pesquisa para um runtime PSP integrado, AOT Allegrex/VFPU genérico offline
e execução do firmware/XMB original. Código e documentação próprios: BSD-3-Clause.
Windows x64 é o primeiro alvo; Linux x64 e macOS Apple Silicon vêm depois.

**Estado atual: integração do runtime nativo; jogabilidade não validada.** O importador
C++20 e o núcleo MIT PSPRecomp aprovado preparam módulos ELF/PRX offline. Uma sessão
nativa limitada executa a inicialização original do LEGO Batman através dos serviços
de threads, memória, HLE e inicialização gráfica. Uma única máquina possui os serviços
iniciais de kernel, mídia, GE, display, áudio e controles; contratos incompletos param
explicitamente. A DLL ATRAC separada e o backend H.264 do Windows decodificam mídia
original autorizada em verificações dos codecs. A tela legal, a introdução DC em 3D
e a tela animada de título do LEGO Batman foram inspecionadas visualmente. New Game
chega ao vídeo original, à introdução do capítulo e à primeira rua jogável de Gotham,
com HUD e personagens originais. O jogo produz PCM ATRAC não
silencioso consumido pelo dispositivo Windows, com áudio audível confirmado pelo
mantenedor. Botões chegam ao código original, e o mantenedor confirmou os controles funcionando.
O mantenedor confirmou a chegada ao gameplay e relatou execução muito lenta.
Estabilidade, fidelidade e desempenho continuam requisitos de integração. Firmware/XMB e suporte
aos cinco modelos não estão validados.
A1–A4 foram aprovadas em 07/12/2026.
O experimento posterior de otimização/Direct3D apresentou corrupção visual relatada
sem ganho demonstrado de desempenho no gameplay. O Direct3D foi retirado, e o runtime
em software anterior e a biblioteca AOT diagnóstica `/Od /Ob0` foram restaurados.
O caminho restaurado voltou ao gameplay original de Gotham com HUD, cenário e
personagens reconhecíveis. O mantenedor confirmou o gameplay e a lentidão persistente.
Depois foi reproduzido e corrigido um erro de tipo no GE: coordenadas negativas de
vértices de 16 bits eram promovidas a números positivos enormes. Views de memória,
rasterização por núcleos da CPU e cópia de scanout em blocos são candidatas opcionais.
Uma comparação no cenário original reduziu o custo do GE por lista em cerca de 12%;
isso não comprova gameplay em velocidade plena. A candidata AOT `/O2` com o GE
corrigido já chega ao gameplay/HUD original de Gotham pela navegação automatizada;
comandos temporizados do analógico e X movem Batman e produzem um salto visível.
Leituras de 16/32 bits da CPU com validação, seleção de filtros iguais e consultas limitadas
à fila do Windows reduziram custos medidos; o runtime atualizado voltou ao gameplay
interativo pela automação. Relatórios de custo por componente e snapshots de estado por
desenho no GE reduziram o custo medido do GE por quadro. O áudio do host agora segue a
posição de reprodução do dispositivo e os timestamps PES ficam com a unidade de acesso a
que pertencem, então o filme de introdução original apresenta cerca de 30 quadros
decodificados por segundo com áudio ATRAC em tempo real. Lotes de desenhos pequenos
rasterizados em paralelo por linhas reduziram pela metade o custo do GE por lista na cena
de introdução da rua de Gotham, renderizada pelo motor do jogo, que subiu de cerca de 9 para
14 fps. As unidades geradas agora cobrem 4 KiB, porque o MSVC deixava de otimizar unidades
de 16 KiB; o tempo de CPU do guest por lista ali caiu mais da metade, chegando a cerca de
17 fps. Mais quatro patches do SDK, versões da CLUT que mantêm a fila de raster entre
recargas de paleta e blocos finais de raster menores levaram essa introdução a cerca de
19 fps com quatro lanes de raster; oito lanes, que rasterizam um lote enquanto o GE
decodifica o próximo, chegam a cerca de 24 fps. O gameplay real andando pela rua, depois
dessa introdução, rodava a cerca de 15–16 fps com oito lanes, após o skinning vetorizado e
o preparo de triângulos com dados por vértice em cache. Com a geometria dos desenhos em
lote também transformada nas lanes, um lock de áudio que não bloqueia mais a thread da
máquina e esperas ociosas que terminam no próximo prazo do guest, o gameplay parado e
andando chega a cerca de 21 fps e a introdução a cerca de 26–27 fps. Executar as listas de
exibição numa thread do GE ao lado da CPU do guest (A6) elevou o gameplay automatizado,
parado e andando, a cerca de 29–30 fps. Primitivos de linha, que o gancho desenha, agora são
rasterizados pela regra de saída do losango; o mantenedor confirmou o gancho funcionando em jogo.
A velocidade original do gameplay ainda não foi atingida. Desempenho e estabilidade
continuam pendentes.

## Experiência obrigatória

`POWER ON → firmware original → XMB/VSH original → selecionar jogo → jogo nativo → HOME/encerramento → XMB original`

O launcher de gerenciamento do PC importará, identificará, preparará e iniciará
conteúdo local. Boot direto usará os mesmos contratos de máquina, serviços e
armazenamento do boot pela XMB. A XMB executará código e recursos originais do
firmware do usuário; não haverá interface recriada. Suspensão e retomada são metas
de integração explícitas, ainda não implementadas.

As sete fronteiras seguem [x360-native](https://github.com/fabegalo/x360-native),
[ps2-native](https://github.com/fabegalo/ps2-native),
[ps3-native](https://github.com/fabegalo/ps3-native),
[xone-native](https://github.com/fabegalo/xone-native),
[megadrive-native](https://github.com/fabegalo/megadrive-native) e
[snes-native](https://github.com/fabegalo/snes-native). Hardware e serviços internos
são específicos do PSP. Exceções aprovadas em outro projeto não autorizam interface
substituta de PSP ou integração de código copyleft.

## Modelos e componentes

PSP-1000, PSP-2000, PSP-3000, PSP Go e PSP Street pertencem ao mesmo projeto, com
perfis distintos. RAM, UMD, Memory Stick, armazenamento interno do Go, geração de
firmware e periféricos devem respeitar o modelo real. Consulte a
[matriz de perfis](docs/architecture.md#hardware-profiles).

Allegrex/VFPU, Media Engine, GE/display, memória/caches/DMA, interrupções/temporizadores,
kernel/threads/PRX/NIDs, áudio/vídeo, controles, UMD, saves e flash são componentes
obrigatórios. Esta lista não significa que já estejam implementados.

## Contrato de execução

Módulos originais serão preparados offline e compilados em artefatos nativos.
Sem JIT ou fallback interpretado silencioso. Código modificado exige variantes
preparadas e verificadas, com invalidação coerente; variante desconhecida interrompe
explicitamente a sessão. Correções pertencem aos componentes compartilhados,
sem ports específicos por jogo.

Importação, identificação de módulos, geração, compilação, menu e jogabilidade
são níveis distintos de evidência. O primeiro marco funcional exige progressão
de software original com vídeo produzido pelo guest, áudio audível e controles.
O próximo exige XMB original → jogo preparado → HOME → XMB original, com saves persistentes.

## Conteúdo e dependências

Firmware e software autorizados devem ser fornecidos localmente pelo usuário.
Não distribuímos firmware, jogos, chaves, dumps, saves ou traduções proprietárias.
O núcleo MIT PSPRecomp está fixado com hashes verificados de fontes e patches.
[deps.lock.json](deps.lock.json) separa dependências integradas de referências auditadas.
O núcleo GPL de execução, HLE e GPU do PPSSPP continua sendo apenas referência.
A4 aprova explicitamente os arquivos ATRAC licenciados separadamente sob LGPL em
uma DLL substituível e a API H.264 do Windows Media Foundation; veja os
[avisos de terceiros](THIRD_PARTY_NOTICES.md).

## Compilar e preparar

Requisitos: Git, PowerShell 7, CMake 3.24+ e Visual Studio 2022 C++ Build Tools com
Windows SDK. Nenhum toolchain é instalado automaticamente. Em um terminal de desenvolvimento:

```powershell
./scripts/bootstrap.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel 3
ctest --test-dir build -C Release --output-on-failure
./scripts/import.ps1 -Source 'content/games/seu-jogo.iso'
./scripts/prepare.ps1 -Module '<caminho ELF informado pelo importador>'
cmake --build build --config Release --target psp-session
./build/Release/psp-session.exe '<pasta-preparada>/module.elf' 'content/games/seu-jogo.iso'
```

Coloque jogos em `content/games`, homebrews opcionais em `content/homebrew` e firmware
em `content/firmware`; o bootstrap cria essas pastas ignoradas pelo Git. A inspeção
e extração também estão disponíveis em `build/Release/psp-native.exe`. O importador
aceita arquivos, ainda não árvores de diretórios. Preparação de entradas criptografadas/
comprimidas e extração PSAR de firmware continuam explicitamente não suportadas.
As sessões de diagnóstico têm limite padrão de 60 segundos; `PSP_NATIVE_SESSION_SECONDS`
aceita inteiros de 1 a 3600 para execuções mais longas. Exigem exatamente o módulo
compilado no executável. A ISO fornecida deve conter esse mesmo módulo original.
Inicializar a sessão ou abrir o dispositivo de áudio não comprova jogabilidade. Consulte a
[arquitetura aprovada](docs/architecture.md#approved-decisions) e os [critérios de aceitação](docs/testing.md).

Para automatizar a navegação nos menus originais, defina `PSP_NATIVE_INPUT_FILE`
antes de iniciar a sessão. O adaptador opcional mantém botões/analógico do PSP pelo
tempo solicitado, sem depender do foco da janela; teclado/gamepad voltam ao encerrar
o comando. Consulte [automação de controles](docs/testing.md#controller-automation)
para o formato local e `scripts/send-input.ps1`. A lógica original do jogo é preservada.

A preparação offline usa `-Optimization release` por padrão para `/O2`, com
`-Optimization diagnostic` disponível para `/Od /Ob0`. O modo escolhido fica
registrado no novo recibo. Alterar o lock de dependências exige nova preparação;
bibliotecas e recibos anteriores são preservados, sem trocar sua identificação.
