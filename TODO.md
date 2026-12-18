# TODO

## Menu F10  (v1 em src/cheats.c; F10 abre, Load do slot 10 virou Ctrl+F10)
Apertar F10 abre um menu com:

### Cheat menu (checkboxes, **individual por player** — P1 e P2)
- [x] Invulnerabilidade
- [x] Liberar todas as roupas
- [ ] Voar pelo cenário (falta achar o controle de gravidade/Y do jogador)
- [x] Moedas infinitas
- [x] Vidas infinitas
- [x] Poder infinito
- [x] Mesmo input para os dois players (global; P2 copia o P1)
- [ ] Desabilitar música (global) (hook de som já existe em coop.c on_sound, ids $40-$EF = música)
- [ ] Pesquisar na internet cheats/códigos conhecidos do jogo (referência)

### Level selector
- [ ] Escolher fase direto pelo menu (fase = world $02AB + area $02AC; MQ_START_LEVEL em main.c já faz isso no boot; falta trocar de fase com o jogo rodando)

## Bugs / ajustes
- [x] Z-index da Minnie: aparece por baixo da porta; itens aparecem sobre a mão dela (coop_skin.c p1_last_slot: logo atrás do último sprite do Mickey na OAM exibida)
- [x] Mickey anda para a direita toda vez que entra numa porta (não deveria) — a passada da P2 (roda antes) consumia a flag $02BB da queda inicial; agora coop.c a preserva
- [x] Minnie morre definitivamente por falta de vidas → a música não volta, player 1 morre parece que a musica n volta (a música da fase não passava pelo hook; agora lida do anel $030A)
- [ ] Minnie não parece "piscar" durante a invulnerabilidade
- [x] pegar o coração que aumenta a quantidade de coração deveria servir pros dois players (share_max_hearts)
- [ ] camera coop quebra os chefes
= [ ] minnei precisa da pose de vitoria no fim da fase

### Sem vidas → balão
- [ ] Ao soltar do balão em posição inválida (dentro de parede/chão), colocar na última posição de chão válida do outro player

## Features
- [x] Widescreen (mod mq.widescreen, src/widescreen.c): largura pela forma da janela, MQ_WS=<px> força
- [ ] Widescreen: inimigos podem surgir dentro da margem (spawn em câmera+$110); não verificado
- [ ] Slowdown após abrir as caixas (provavelmente já resolvido numa "fastrom" — checar como)
