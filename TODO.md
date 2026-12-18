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
- [ ] Z-index da Minnie: aparece por baixo da porta; itens aparecem sobre a mão dela
- [x] Mickey anda para a direita toda vez que entra numa porta (não deveria) — a passada da P2 (roda antes) consumia a flag $02BB da queda inicial; agora coop.c a preserva
- [ ] Minnie morre definitivamente por falta de vidas → a música não volta
- [ ] Minnie não parece "piscar" durante a invulnerabilidade

### Sem vidas → balão
- [ ] Player sem vidas volta como balão, mas não consegue sair sozinho; o outro player precisa soltá-lo
- [ ] Ao soltar do balão em posição inválida (dentro de parede/chão), colocar na última posição de chão válida do outro player

### Cutscene inicial (após passar pela porta) — comportamento inconsistente
- [ ] Minnie fica opaca e se mexe durante a cutscene; sprites da porta corrompem
- [ ] Minnie deve ser teleportada para o lado esquerdo do Mickey e ficar parada
- [ ] Blocos já estão liberados e o Mickey fica parado "olhando" mesmo sem a cutscene

## Features
- [ ] Botão de correr (como mod; escolhi o recompile por parecer ter suporte a mods)
- [ ] Slowdown após abrir as caixas (provavelmente já resolvido numa "fastrom" — checar como)
