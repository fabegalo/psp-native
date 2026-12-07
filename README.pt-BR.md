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

**Estado atual: auditoria de referências e propostas arquiteturais.** Este repositório
ainda não implementa nem valida runtime, integração de recompilador, launcher,
alvo de compilação, boot original ou jogabilidade. Nenhum modelo está certificado.
As escolhas de implementação descritas na arquitetura aguardam aprovação.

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
Ainda não há dependências de terceiros integradas. [deps.lock.json](deps.lock.json)
separa revisões auditadas de dependências de compilação aprovadas.
PPSSPP é referência técnica; não é executor nem runtime GPL importado.

Ainda não existem comandos de build/execução porque não há executável. A aprovação
das [propostas concretas](docs/architecture.md#decisions-awaiting-approval) precede
a integração do runtime; um alvo CMake vazio não demonstraria funcionalidade.
