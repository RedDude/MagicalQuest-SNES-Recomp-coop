# Notas do repo de referência MagicalQuestTrilogy-NX

Fonte: https://github.com/simplePsyduck/MagicalQuestTrilogy-NX (MIT, emulador C++ para Switch).
Cópias em `docs/ref_mqnx/` (`mq.cpp`, `mq.h`, `magical-quest-widescreen.md`, `LICENSE.MIT`).
Não há cheats nem seletor de fase no repo público (só a flag `cheats.flags` em config.cpp).

## RAM / ROM confirmados (batem com o que já usamos em `src/coop.c`)

| Endereço | O que é |
|---|---|
| `$7E:0490` + n*0x50 | Tabela de objetos, 31 slots; slot 0 = jogador |
| obj+0x00 | ≠0 = slot em uso |
| obj+0x06 | tipo (kind) do objeto |
| obj+0x08 | flags (bit `$4000` = na tela) |
| obj+0x0B..0D | X 24 bits (ponto fixo); obj+0x0C..0D = X inteiro |
| obj+0x0F | Y inteiro |
| obj+0x14 | direção (≠0 = esquerda); obj+0x19..1B = velocidade X |
| `$1AF1` / `$1AF5` | câmera X / Y |
| `$1D82` / `$1D84` | limite direito / baixo da câmera |
| `$1D8D` | trava da câmera: 1 = mid-boss, 2 = boss |
| `$02AD` | número da fase (stage) |
| `$049C` | X do jogador |
| `$0403` | orçamento de sprites (de 128) |
| `$18` | dificuldade |
| `$1DBC/$1DBE` | centro da câmera (cam+128), usado nos testes de alcance dos objetos |
| `$7E:FA80` | buffer OAM |
| `$194F-$1952` / `$1953-$1956` | pool de 4 objetos de instância limitada + tipos (controlador de cutscene, NPC, bosses) |
| `$7F:FC22` / `$7F:FE22` | tabela de páginas BG1 / BG2 |
| `$1D6B..$1D77` | cópia do scroll BG1/BG2 que o NMI escreve |

PCs úteis para hook (equivalente ao `markExec` deles):
- `$01:8472` topo do loop de gameplay (1x por frame)
- `$01:928A` desenha um objeto; `$01:91A7` zera a lista OAM; `$00:816A` DMA da OAM
- `$01:E503` mantém objeto dentro da câmera (cam+16..cam+240)
- `$02:F1B0` spawn inicial da fase; `$02:F2EC` spawn de um bucket
- `$02:91DD` espera do controlador de mid-boss
- `$09:F89C` caminhada do Mickey no cartão de título da fase
- `$01:F212` loop da tela de fase concluída
- `$01:A0DA` objeto move por sua velocidade

Tabelas de ROM (offset de arquivo LoROM) que o widescreen alarga:
- `$00:B9CC` (0x39CC, 40 B) corte "na tela"
- `$00:CD02` (0x4D02, 0x6C B) alcance ativo
- `$02:F1E3`/`$02:F1F6`/`$02:F206`/`$02:F2D6` janela de spawn

## O que dá para usar nos nossos itens do TODO

- **Widescreen:** a parte de ROM (tabelas acima) é portável, se o recomp lê esses dados de um buffer em memória. A parte do PPU (margens, HUD remap, decodificação de tiles fora da VRAM) depende do renderer do snesrecomp e é trabalho grande. Ver `ref_mqnx/magical-quest-widescreen.md`.
- **Bug da cutscene inicial (Minnie/porta):** o pool de 4 objetos (`$194F`) e o controlador de cutscene são o lugar para investigar.
- **Cheats F10:** nenhum endereço novo veio de lá. Os que temos estão em `coop.c`/`coins.c`: vidas `$0372`, corações `$02B0/$02B1`, roupa `$02B2/$02B3`, magia `$02B7/$02B8`, roupas liberadas `$02C0-$02C3`, moedas `$02A8-$02AA`.
- **Seletor de fase:** só sabemos que `$02AD` guarda o número da fase. Falta achar a rotina que carrega a fase (não está no repo deles).
