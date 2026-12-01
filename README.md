# MPGTA San — Co-op para GTA San Andreas: The Definitive Edition (até 5 jogadores)

Projeto cooperativo online para **GTA San Andreas — The Definitive Edition (PC x64)**, adaptado para campanhas de **2 a 5 jogadores** (ideal para jogar via Radmin VPN ou LAN/Internet).

---

## O que tem nesta versão

- **Campanha para até 5 jogadores:** o Host escolhe de 2 a 5 jogadores no menu **F9** (padrão `5`). Missões, textos, blips, marcadores, clima, veículos, NPCs, armas e recompensas são sincronizados entre todos.
- **Cutscenes para 5 jogadores:** posicionamento remodelado para até 4 parceiros, com sorteio aleatório de **2 parceiros se beijando** a cada cutscene e **reações aleatórias** para os demais.
- **Dificuldade dinâmica opcional nas missões:** escalona a resistência dos inimigos e veículos de missão e o dano recebido conforme o número de jogadores online (2 a 5). Pode ser ligada/desligada pelo **F9** (antes ou durante o jogo) ou via `/difficulty` no chat.
- **Modo `/racha` no Free Roam (2 a 5 jogadores):** marque um waypoint no mapa e desafie a galera com aposta em dinheiro, opção de carros iguais e **grid de largada 2×2 estilo Fórmula 1**.
- **Correções para grupos maiores:** assentos de passageiros sem conflito quando 2 jogadores entram juntos, posições de artilheiros e missões RC do Zero ajustadas para 5 pessoas.
- **Chat de texto, chat de voz, animações (`U`), presentes (`F2`) e `/tp`.**

---

## Instalação (todos os jogadores)

1. Baixe o `.zip` mais recente na aba [**Releases**](../../releases).
2. Abra a pasta do jogo:
   ```text
   ...\GTA San Andreas - Definitive Edition\Gameface\Binaries\Win64\
   ```
3. Extraia o `.zip` e copie para dentro de `Win64\`:
   - `coop.asi`
   - a pasta `coop\` inteira
   - `version.dll` (tirando de dentro de `asi-loader\` e colocando **solto** em `Win64\` ao lado de `SanAndreas.exe` e `coop.asi`)
4. Abra o jogo normalmente, carregue um save (ou inicie um Novo Jogo) e aperte **F9**.

> **Importante sobre saves:** o Host deve salvar a campanha nos **Slots 1 a 7** (nunca no **Slot 8**, que é usado internamente pelo mod). Os saves dos parceiros não são sobrescritos enquanto estiverem conectados.

---

## Comandos e Teclas

| Tecla / Comando | Função |
|---|---|
| **F9** | Abre o menu do mod (Host / Join, número de jogadores, dificuldade dinâmica, teclas) |
| **T** | Chat de texto |
| **B** | Chat de voz (push-to-talk) |
| **G** | Entrar no carro próximo como passageiro |
| **U** | Menu de animações (`Espaço` ou `F` para cancelar) |
| **F2** | Lista de jogadores (enviar dinheiro/armas, `/tp`) |
| **F7** | Ocultar/mostrar interface |
| **Y / N** | Aceitar ou recusar convites (`/racha`, `/tp`, animações) |
| `/difficulty` | (Host) Liga/desliga a dificuldade dinâmica das missões ao vivo |
| `/racha [aposta] [igual]` | Inicia um racha até o waypoint marcado no mapa (ex.: `/racha 5000 igual`) |
| `/racha cancelar` | Cancela o racha atual |
| `/tp [nome]` / `/tphere [nome]` | Pede teleporte até/de um amigo |
| `/kick <nome>` | (Host) Expulsa um jogador |

---

## Como compilar do código-fonte

Requisitos: Python 3.12+ e toolchain `llvm-mingw` em `toolchain/llvm-mingw` (no Windows, rode `tools/get-toolchain.ps1`; no Linux/macOS, descompacte a release `llvm-mingw-*-ucrt-*` em `toolchain/llvm-mingw`).

```bash
python3 tools/build.py --arch x64
```

Os binários gerados saem em `build/release-x64/bin/coop.asi` e `build/release-x64/bin/coop-server.exe`.

---

## Licença

Distribuído sob a licença **MIT** (veja [LICENSE](LICENSE)). Projeto derivado de base open-source licenciada em MIT.
