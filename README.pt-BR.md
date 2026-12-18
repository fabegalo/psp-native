<div align="center">

<img src="docs/assets/psp-native-banner.png" alt="psp-native — arte conceitual do PlayStation Portable com AOT e XMB original" width="100%" />

</div>

<sub>Arte conceitual, não uma captura do psp-native. A XMB/VSH original roda apenas em builds de desenvolvimento, não no pacote publicado; veja o estado real da implementação abaixo.</sub>

# psp-native

**Software original do PlayStation Portable por recompilação estática antecipada.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Arquitetura](docs/architecture.md) · [Auditoria](docs/reference-audit.md) · [Validação](docs/testing.md) · [Licenças](THIRD_PARTY_NOTICES.md)

Projeto de pesquisa para um runtime PSP integrado, AOT Allegrex/VFPU genérico offline
e execução do firmware/XMB original. Código e documentação próprios: BSD-3-Clause.
Windows x64 é o primeiro alvo; Linux x64 e macOS Apple Silicon vêm depois.

**Estado atual: prévia técnica 0.1.0-preview.1 (Windows x64).** Um título foi jogado a
partir do executável original: LEGO Batman (ULUS10380), em boot direto no perfil PSP-1000,
chega à introdução, aos vídeos, aos menus e ao gameplay de Gotham originais, com áudio,
controles e gancho. Com os padrões deste pacote o gameplay de Gotham rodou a cerca de
15–19 fps na rota automatizada, e a 23–27 fps com as leituras diretas do GE (opcionais),
com outros programas ocupando 6–10 núcleos; execuções com menos carga e leituras diretas
chegaram a 29–30 fps ([evidências](docs/testing.md#observed-integration-evidence)). Isso não é compatibilidade
com o jogo inteiro: progressão completa, salvar/recarregar, suspensão/retomada, os outros
modelos e o firmware/XMB original não estão validados. **Este pacote não inicia a XMB
original**; o launcher gerencia conteúdo e nunca a imita.

**Builds de desenvolvimento (fora do pacote).** Na `main`, o probe de desenvolvimento
`check-prx --start-vsh` entra diretamente na VSH 6.61 (01g) do próprio usuário, não a partir do
POWER ON. A XMB original é desenhada, navega e toca seus sons, inicia God of War: Chains of
Olympus pelo disco, e o HOME volta à XMB para o próximo lançamento no mesmo processo. O combate
chegou a uma mediana de cerca de 30 quadros apresentados por segundo com o host ocioso (tempos de
quadro de 33/39/43 ms na mediana e nos percentis 95 e 99), e menos quando outros programas ocupam a
CPU ([evidências](docs/testing.md#observed-integration-evidence)). Esse caminho exige build a
partir do código-fonte, o seu próprio firmware e um índice da VSH decriptado fora do psp-native,
e não está validado.

## Download e instalação

Baixe `psp-native-0.1.0-preview.1-windows-x64.zip` em
[GitHub Releases](https://github.com/fabegalo/psp-native/releases) e confira-o com o
SHA-256 que o GitHub mostra ao lado dele. Extraia em qualquer pasta e execute `psp-native.exe`; nada é
instalado e a pasta nunca é alterada. Biblioteca, configurações, preparações, Memory Stick
e saves ficam em `%LOCALAPPDATA%\psp-native`, então um pacote novo pode substituir a pasta
antiga. Windows x64 é a única plataforma publicada: os adaptadores de janela, áudio,
controles e vídeo da sessão existem só nele. A CI compila e testa os outros cinco alvos
como candidatos não publicados, ainda não validados nesses sistemas (veja as
[notas da versão](docs/releases/0.1.0-preview.1.pt-BR.md)).

## Requisitos

- Windows 10 ou 11, x64; CPU com quatro núcleos ou mais (a thread do GE e as faixas de
  rasterização rodam ao lado da CPU do guest). Gamepad XInput é opcional.
- Microsoft C++ Build Tools (Visual Studio 2022 ou posterior, "Desenvolvimento para desktop
  com C++" com um Windows SDK). Cada jogo é compilado no seu computador, e a Microsoft não
  permite redistribuir o compilador. **Diagnóstico** mostra o que falta e pode abrir o
  instalador da Microsoft pelo winget, somente depois da sua confirmação. Python, CMake e
  Ninja já vêm no pacote.
- Cerca de 1,5 GB livres para o cache de compilação compartilhado e cada jogo preparado
  (LEGO Batman: 1,1 GB no total).

## Preparar e jogar

<p align="center">
<img src="docs/assets/screenshots/launcher-home.pt-BR.png" alt="psp-native launcher home" width="49%" />
<img src="docs/assets/screenshots/launcher-library.pt-BR.png" alt="psp-native launcher library" width="49%" />
</p>

<sub>Capturas do launcher (pacote de release, conteúdo de teste sintético próprio).</sub>


1. **Biblioteca → Importar…** uma ISO de UMD, PBP, ELF ou PRX extraída por você.
   O launcher identifica o arquivo sem alterar o original.
2. **Preparar** executa tudo automaticamente: identificação, extração do módulo, análise,
   tradução Allegrex/VFPU offline, compilação nativa e ligação. O progresso mostra cada
   etapa; a primeira preparação de um jogo é demorada (LEGO Batman: cerca de duas horas com
   seis tarefas de compilação em uma CPU de 16 threads com carga de fundo) e as seguintes
   reutilizam o resultado verificado. Uma etapa com falha para com o motivo e pode ser repetida.
3. **Jogar** inicia uma sessão nativa; fechar a janela a encerra. Nada é compilado durante
   a sessão e uma variante executável desconhecida para explicitamente.

Ajustes da próxima sessão: **Modelos de PSP** (só o PSP-1000 funciona), **Áudio e vídeo**
(escala da janela, volume, GE em thread própria ou síncrono para diagnóstico, faixas de
rasterização, capturas opcionais) e **Configurações** (otimização e tarefas da preparação).

## Controles

| PSP | Teclado (padrão) | Gamepad XInput |
| --- | --- | --- |
| Direcional | Setas | Direcional |
| Analógico | I / K / J / L | Analógico esquerdo |
| Xis / Círculo / Quadrado / Triângulo | Z / X / A / S | A / B / X / Y |
| L / R | Q / W | LB / RB |
| START / SELECT | Enter / Shift | Start / Back |
| HOME (pedido de saída do próprio jogo) | Esc | — |

As teclas podem ser remapeadas em **Controles**; F8 é reservado (liga/desliga as faixas de rasterização).

## Saves e atualizações

Os saves ficam no Memory Stick virtual do modelo (`%LOCALAPPDATA%\psp-native\state\psp-1000\ms0`).
**Saves** lista os saves por jogo, exporta uma cópia para uma pasta e importa um save; a
importação nunca sobrescreve em silêncio e guarda o save anterior em `save-backups`.
**Sobre** consulta o GitHub em busca de uma release mais nova do canal escolhido e abre a
página dela; nunca baixa nem instala nada.

## Compatibilidade

| Software | Executável | Resultado nesta prévia |
| --- | --- | --- |
| LEGO Batman (ULUS10380, EUA) | ELF simples | Boot direto no PSP-1000: introdução, vídeos, menus, gameplay de Gotham com áudio, controles e gancho; cerca de 15–19 fps na rota automatizada com as leituras verificadas do GE (padrão) e 23–27 fps com as leituras diretas opcionais (ambos com muita carga de fundo). Não certificado até o fim do jogo. |
| God of War: Chains of Olympus (UCUS98653, EUA 1.00) | EBOOT criptografado | Preparação offline opcional com ferramenta externa (abaixo); a inicialização nativa passa pela configuração de eDRAM e chega ao carregamento do PRX original de áudio, ainda não implementado. Sem frames do jogo ou gameplay. |
| God of War: Ghost of Sparta | EBOOT criptografado | Identificado; preparação offline e execução nativa não testadas. |
| Firmware / XMB original | PBP de atualização 6.61 | Guardado e identificado; não inicializa a partir deste pacote. |

Outros títulos não foram testados: importar ou preparar com sucesso não comprova compatibilidade.
A tabela descreve o pacote; os builds de desenvolvimento vão além, como descrito acima.

## Solução de problemas

- *Ferramentas de preparação ausentes*: abra **Diagnóstico**, instale o C++ Build Tools e clique em **Verificar de novo**.
- *Executável criptografado*: a preparação offline pode usar o
  [pspdecrypt 1.0 para Windows](https://github.com/John-K/pspdecrypt/releases/tag/1.0),
  instalado separadamente (GPLv3; [código-fonte correspondente](https://github.com/John-K/pspdecrypt/tree/e1c1dd6adccc84e0b95c0036d5343237fb06d7d5)).
  Defina `PSP_NATIVE_DECRYPT_TOOL` com o caminho absoluto do `pspdecrypt.exe` antes
  de abrir o launcher ou usar a CLI e importe/busque o jogo novamente. Somente o executável oficial verificado da
  versão 1.0 para Windows é aceito; o psp-native não baixa nem inclui a ferramenta.
  Isso prepara localmente o módulo do seu original e não comprova compatibilidade.
- *Firmware não inicializa*: pacotes de firmware são guardados e identificados, mas o
  firmware/XMB original não roda nesta prévia. O probe de VSH para desenvolvimento prefere o
  `flash0:/vsh/etc/index_01g.dat` decriptado fora do psp-native (por exemplo, a partir do seu
  próprio console): `prepare-prx --vsh-set FLASH0 --decrypted-index index_01g.dat` confere
  modelo, tamanho, estrutura e versão com o contêiner original, que fica intacto, e o guarda
  com um recibo SHA-256 nos dados locais. Sem ele, o `vsh/etc/version.txt` da mesma instalação
  é usado provisoriamente quando versão, tamanho e estrutura conferem.
- *Sessão lenta*: feche outros programas pesados, mantenha o GE em thread própria e as faixas
  de rasterização em automático; o GE síncrono serve para diagnóstico e é mais lento. As
  leituras diretas do GE, mais rápidas, ainda são um candidato não validado: defina a variável
  de ambiente `PSP_NATIVE_GE_READS=direct` antes de abrir o launcher para testá-las e relate
  diferenças na imagem.
- *A sessão para com um motivo*: o log no painel de tarefas indica o contrato não
  implementado; [relate](https://github.com/fabegalo/psp-native/issues) sem anexar jogos,
  firmware ou capturas de conteúdo comercial.

## Experiência obrigatória

`POWER ON → firmware original → XMB/VSH original → selecionar jogo → jogo nativo → HOME/encerramento → XMB original`

O launcher de gerenciamento do PC importa, identifica, prepara e inicia conteúdo
local. Boot direto usará os mesmos contratos de máquina, serviços e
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

## Compilar a partir do código-fonte

Requisitos: Git, PowerShell 7, Python 3.10+, CMake 3.24+, Ninja e Visual Studio 2022 ou
posterior C++ Build Tools com Windows SDK; Qt 6.8 para o launcher. Nenhum toolchain é
instalado automaticamente. Em um terminal de desenvolvimento x64:

```powershell
./scripts/bootstrap.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH=<Qt 6.8 msvc2022_64>
cmake --build build --config Release --parallel 3
ctest --test-dir build -C Release --output-on-failure
python scripts/psp.py play content/games/seu-jogo.iso
```

`scripts/psp.py` (`identify`, `import`, `prepare`, `play`) é a mesma automação usada pelo
launcher; as preparações usam uma build Ninja própria em `.local/build`. Coloque jogos em
`content/games`, homebrews em `content/homebrew` e firmware em `content/firmware`; essas
pastas são ignoradas pelo Git. O importador aceita arquivos, ainda não árvores de
diretórios; entradas de boot criptografadas/comprimidas exigem a ferramenta opcional
acima, e a extração PSAR de firmware continua sem suporte. `python scripts/psp.py --help` lista as opções da sessão (`--seconds`
limita uma execução medida; `--ge sync`, `--lanes`, `--captures`). `scripts/package.py`
monta um pacote de release fora da árvore de código e `scripts/verify_package.py` o
verifica; veja o [processo de release](docs/testing.md#release-packages).

Para automatizar a navegação nos menus originais, defina `PSP_NATIVE_INPUT_FILE`
antes de iniciar a sessão. O adaptador opcional mantém botões/analógico do PSP pelo
tempo solicitado, sem depender do foco da janela; teclado/gamepad voltam ao encerrar
o comando. Consulte [automação de controles](docs/testing.md#controller-automation)
para o formato local e `scripts/send-input.ps1`. A lógica original do jogo é preservada.

O launcher e `scripts/psp.py` usam a preparação automática (`--optimization auto`) por
padrão. Reutilizam uma biblioteca Release verificada ou, na ausência dela, uma
biblioteca Diagnóstico verificada. A primeira compilação usa Diagnóstico (`/Od /Ob0`)
com até 32 arquivos gerados por grupo no MSVC. Release (`/O2`) demora mais para
preparar e pode rodar mais rápido. As preferências salvas são preservadas.
O recibo registra o modo efetivo. Alterar o
lock de dependências exige nova preparação; bibliotecas e recibos anteriores são
preservados, sem trocar sua identificação. Consulte a
[arquitetura aprovada](docs/architecture.md#approved-decisions) e os [critérios de aceitação](docs/testing.md).
