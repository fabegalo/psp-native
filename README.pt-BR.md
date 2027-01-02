# psp-native

[English](README.md) · [Tutorial](https://fabegalo.github.io/native-projects/pt-br/tutorials/#psp-native) · [Resultados](docs/testing.md)

Execute software do PlayStation Portable no Windows, no Linux e no macOS com recompilação local de código Allegrex pelo PSPRecomp.

<p align="center">
  <img src="docs/assets/screenshots/lego-batman.png" width="49%" alt="Batman e Robin nas ruas de Gotham" />
  <img src="docs/assets/screenshots/chains-of-olympus.png" width="49%" alt="Kratos em combate na Ática" />
  <br />
  <sub>LEGO Batman e God of War: Chains of Olympus no perfil PSP-1000, em Windows x64.</sub>
</p>

## Compatibilidade

LEGO Batman, GTA: Vice City Stories e Chains of Olympus chegaram ao gameplay pela XMB original no perfil PSP-1000. Os perfis PSP-2000, PSP-3000 e PSP Street abrem os menus da própria XMB e já iniciaram LEGO Batman e voltaram dele. O perfil PSP Go abre os menus da sua XMB; sem drive de UMD, não aceita disco, então nenhum jogo começa por eles; quatro jogos de disco rodaram nesse perfil só por uma inicialização de diagnóstico. Os jogos completos ainda aguardam validação. Esses testes foram no Windows x64; o Linux x64 já iniciou a XMB original e reproduziu o vídeo de abertura de LEGO Batman, e Windows ARM64, Linux ARM64 e macOS só passaram pelos testes automáticos. No Linux e no macOS ainda não há suporte ao diálogo original de salvamento nem aos arquivos protegidos do disco. Cada [versão](https://github.com/fabegalo/psp-native/releases) lista o que foi medido.

## Instalar

Baixe o pacote do seu sistema em [Releases](https://github.com/fabegalo/psp-native/releases) e extraia em qualquer pasta. Preparar um jogo o compila no seu computador; o launcher instala as ferramentas para isso quando você escolhe **Instalar ferramentas**:

- **Windows x64 e ARM64:** baixa o compilador LLVM (cerca de 900 MB) e abre o instalador do C++ Build Tools da Microsoft, se ele faltar. Você aceita ali a licença da Microsoft e o pedido de administrador.
- **Linux x64 e ARM64** (Ubuntu 24.04, Debian 13 ou outro desktop com glibc 2.39 ou posterior): baixa um compilador particular (cerca de 90 MB) para a sua pasta de usuário. O sistema não muda e nenhuma senha é pedida.
- **macOS 14.4 ou posterior:** abre o instalador das Command Line Tools da Apple, se faltarem. O aplicativo não é notarizado: antes de abri-lo pela primeira vez, execute `xattr -dr com.apple.quarantine` na pasta extraída.

`python scripts/psp.py tools` faz o mesmo sem o launcher.

## Compilar a partir do código-fonte

<details>
<summary>Comandos de compilação</summary>

Para compilar no Windows, use Git, PowerShell 7, Python 3.10+, Ninja, o Windows SDK
e as bibliotecas C++ do Visual Studio 2022 ou posterior. O launcher usa Qt 6.12.1.
A primeira compilação ou preparação de jogo instala o LLVM 23.1.7 na pasta do usuário após
verificar o SHA-256. Ambas usam o mesmo clang-cl e lld-link. No Linux e no macOS, o
código-fonte usa o Clang do sistema e precisa do SDL 3.2 ou posterior para a janela
(`-DCMAKE_PREFIX_PATH="<Qt>;<SDL3>"`); no Linux, também de `libavcodec-dev`, `libssl-dev`
e `zlib1g-dev`. Execute `python scripts/cmake_tool.py` para obter o CMake 4.5.2 e o CTest
verificados no projeto e exibir a pasta dos executáveis. O pacote distribuído já inclui o CMake.
Em um terminal de desenvolvimento x64:

```powershell
./scripts/bootstrap.ps1
$env:PATH = "$(python scripts/cmake_tool.py);$env:PATH"
python scripts/bootstrap_qt.py windows-x64 --root .local/qt --cache .local/release-cache
python scripts/configure_windows.py -S . -B build/llvm -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSP_NATIVE_LAUNCHER=ON "-DCMAKE_PREFIX_PATH=$PWD/.local/qt/windows-x64"
cmake --build build/llvm --parallel 3
ctest --test-dir build/llvm --output-on-failure
python scripts/psp.py prepare content/games/seu-jogo.iso --flash0 content/firmware/EBOOT.PBP
python scripts/psp.py play content/games/seu-jogo.iso --flash0 content/firmware/EBOOT.PBP
```

Para compilar com [NativeAchievements](https://github.com/fabegalo/native-achievements), instale o SDK Release do sistema e da arquitetura de destino. Configure o launcher e a compilação Ninja da sessão com
`-DNativeAchievements_DIR=<SDK>`, acrescentando `"-DCMAKE_PROJECT_psp_native_INCLUDE=$PWD/scripts/achievements.cmake"` à compilação da sessão.

`scripts/psp.py` (`identify`, `import`, `prepare`, `play`) é a mesma automação usada pelo
launcher; as preparações usam uma build Ninja própria em `.local/build`. Coloque jogos em
`content/games`, homebrews em `content/homebrew` e firmware em `content/firmware`; essas
pastas são ignoradas pelo Git. O importador aceita arquivos, ainda não árvores de
diretórios. A instalação da atualização do sistema e a preparação de um EBOOT.BIN protegido usam o
[pspdecrypt 1.0](https://github.com/John-K/pspdecrypt), um programa separado (GPLv3, não incluído).
O primeiro uso baixa-o da própria release dele (768 KB) para a pasta `tools` do usuário; só o
executável fixado é aceito. No Linux e no macOS ele baixa o código-fonte da mesma versão, confere-o e
compila-o no seu computador. No Windows, `PSP_NATIVE_DECRYPT_TOOL` seleciona sua própria cópia. `python scripts/psp.py --help` lista as opções da sessão (`--seconds`
limita uma execução medida; `--ge sync`, `--lanes`, `--captures`). `scripts/package.py`
monta um pacote de release fora da árvore de código e `scripts/verify_package.py` o
verifica; veja o [processo de release](docs/testing.md#release-packages).

Em **Console**, adicione a atualização oficial 6.61 de todos os modelos menos o PSP Go (`EBOOT.PBP`): a primeira inicialização instala o sistema do PSP a partir dela. O PSP Go tem a sua própria atualização 6.61. Não é preciso ter a flash0 extraída. Na biblioteca, use **Preparar** antes de **Inserir disco**. Selecione **Iniciar PSP** e escolha **Jogo → UMD** no menu original. Retire o disco para ligar o PSP vazio. A preparação exclusiva para início direto não libera a inserção.

Os pacotes desta revisão para Windows, Linux e macOS incluem o [NativeAchievements](https://github.com/fabegalo/native-achievements). Entre em **Configurações → RetroAchievements → Conta** para jogar no modo casual com ISOs originais compatíveis. No Linux, o serviço Secret Service do ambiente gráfico guarda o token. A XMB, os testes com tempo limitado e os comandos automatizados ficam offline. Saia da conta para desativar.

Para automatizar a navegação nos menus originais, defina `PSP_NATIVE_INPUT_FILE`
antes de iniciar a sessão. O adaptador opcional mantém botões/analógico do PSP pelo
tempo solicitado, sem depender do foco da janela; teclado/gamepad voltam ao encerrar
o comando. Consulte [automação de controles](docs/testing.md#controller-automation)
para o formato local e `scripts/send-input.ps1`. A lógica original do jogo é preservada.

O launcher e `scripts/psp.py` usam a preparação automática (`--optimization auto`) por
padrão. Reutilizam uma biblioteca Release verificada ou, na ausência dela, uma
biblioteca Diagnóstico verificada. A primeira compilação usa Diagnóstico (`/Od /Ob0`)
com até 32 arquivos gerados por grupo. Release (`/O2`) demora mais para preparar e pode
rodar mais rápido. A preparação usa um compilador por CPU lógica enquanto houver
memória livre (`--jobs` substitui esse valor). As preferências salvas são preservadas.
O recibo registra o modo efetivo. Alterar o
lock de dependências exige nova preparação; bibliotecas e recibos anteriores são
preservados, sem trocar sua identificação. Consulte a
[arquitetura aprovada](docs/architecture.md#approved-decisions) e os [critérios de aceitação](docs/testing.md).

</details>

1. Abra **Biblioteca** e importe sua ISO de UMD, PBP, ELF ou PRX.
2. Selecione **Preparar**. Reserve cerca de 1,5 GB para o cache e o jogo preparado.
3. Use **Jogar** para abrir um título compatível. Consulte **Diagnóstico** se faltar uma dependência.

Use somente arquivos que você tem autorização para usar. O projeto não inclui jogos, firmware do console ou chaves.

<details>
<summary>Controles e saves</summary>

| PSP | Teclado (padrão) | Gamepad XInput |
| --- | --- | --- |
| Direcional | Setas | Direcional |
| Analógico | I / K / J / L | Analógico esquerdo |
| Xis / Círculo / Quadrado / Triângulo | Z / X / A / S | A / B / X / Y |
| L / R | Q / W | LB / RB |
| START / SELECT | Enter / Shift | Start / Back |
| HOME | Esc | Pressione o analógico direito (R3) |
| Deslizar a tela (PSP Go) | F9 | — |

As teclas podem ser remapeadas em **Controles**; F8 é reservado (liga/desliga as faixas de rasterização).

Os saves ficam no Memory Stick virtual do modelo (`%LOCALAPPDATA%\psp-native\state\<modelo>\ms0`).
**Saves** lista os saves por jogo, exporta uma cópia para uma pasta e importa um save; a
importação nunca sobrescreve em silêncio e guarda o save anterior em `save-backups`.
**Sobre** consulta o GitHub em busca de uma release mais nova do canal escolhido e abre a
página dela; nunca baixa nem instala nada.

</details>

[Arquitetura](docs/architecture.md) · [Validação](docs/testing.md) · [Referências](docs/reference-audit.md) · [BSD-3-Clause](LICENSE) · [Licenças de terceiros](THIRD_PARTY_NOTICES.md)
