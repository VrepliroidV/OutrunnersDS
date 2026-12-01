# OutRunners DS

<p align="center"><img src="docs/titulo.jpg" alt="OutRunners DS: tela de título nas duas telas do DS" width="360"></p>

Port nativo de **OutRunners** (Mega Drive, SEGA 1994) para o **Nintendo DS**, feito por **Repliroid do Futuro** (Gabriel Calmon).

No Mega Drive o jogo divide a tela entre os dois carros. Aqui cada carro tem a sua tela do DS:

- **tela de cima:** jogador 1;
- **tela de baixo:** o carro do computador.

Cada tela mostra mais da cena no formato do DS, sem esticar a imagem. O código do próprio jogo roda no DS e a imagem é montada pelo hardware do DS. O som (Z80 + YM2612 + PSG) roda no processador ARM7.

Versão atual: **versão de teste 56**. Feito para o DS (também funciona no modo DSi) e para o emulador DraStic.

## Imagens

<table>
  <tr>
    <td align="center"><img src="docs/corrida.jpg" alt="Largada" width="190"><br>Largada</td>
    <td align="center"><img src="docs/cambio.jpg" alt="Escolha do câmbio" width="190"><br>Escolha do câmbio</td>
    <td align="center"><img src="docs/convite.jpg" alt="Globo e convite" width="190"><br>Globo e convite (modo ORIGINAL)</td>
    <td align="center"><img src="docs/controles.jpg" alt="Tela de controles" width="190"><br>Controles</td>
  </tr>
</table>

## A ROM não vem junto

Este repositório **não tem a ROM do jogo** e nenhum dado tirado dela. Você precisa da sua própria cópia de OutRunners para Mega Drive (`.bin`, `.md`, `.gen` ou `.smd`, também dentro de `.zip`).

## Como jogar

1. Abra o montador no navegador do computador ou do celular: **[Montador OutRunners DS](https://vrepliroidv.github.io/OutrunnersDS/montador.html)**. Também dá para baixar o `montador.html` deste repositório e abrir no navegador.
2. Escolha a sua ROM. Ela é usada só no seu navegador; nada é enviado.
3. Baixe o `OutRunners DS.nds` que o montador gera.
4. Rode no DS ou DSi com um flashcart, ou num emulador de DS (DraStic, melonDS).

Outra opção: use o `.nds` sem ROM e coloque a ROM no cartão SD como `outrunners.bin` (ou `.smd`, `.md`, `.gen`), na raiz, em `roms/` ou em `roms/md/`.

## Termos de uso

- Este port é distribuído para uso pessoal: cada pessoa monta o próprio `.nds` com a própria ROM.
- **Não é permitido modificá-lo**, distribuir versões alteradas nem reaproveitar o conteúdo dele (código, gráficos, sons, telas) em outros projetos **sem permissão** do autor, Repliroid do Futuro.
- **Não é permitido vender**, de nenhuma forma (arquivos `.nds`, flashcarts com o jogo, cartuchos repro, coletâneas).
- Não compartilhe o `.nds` com a ROM dentro.
- Para divulgar, compartilhe o link desta página em vez de reenviar os arquivos.
- Quer fazer algo baseado nele? Peça permissão antes.
- Os componentes de terceiros (lista em "Créditos e licenças") continuam com as licenças deles.

## Como compilar

O projeto usa o [BlocksDS](https://blocksds.skylyrac.net/) e o `arm-none-eabi-gcc` do Wonderful Toolchain.

```sh
cd nds
make -f Makefile.arm7          # ARM7: entrada, relógio e som -> build/arm7.elf
make                           # ARM9: o jogo -> template.nds (espaço da ROM vazio)
python3 ../tools/montador/make_page.py template.nds ../montador.html
```

O `template.nds` sai com o espaço reservado para a ROM vazio. O `make_page.py` junta esse `.nds` com `tools/montador/template.html` e `tools/montador/core.js` e gera o `montador.html`.

Para testes locais, `make DEFINES="-DEMBED_ROM"` embute `nds/data/outrunners.bin` no `.nds`. Nunca distribua um `.nds` com a ROM dentro; a pasta `nds/data/` está no `.gitignore`.

## Estrutura

| Pasta | Conteúdo |
|---|---|
| `src/` | O lado Mega Drive: mapa de memória, entrada/saída, interrupções e o VDP (só o estado, sem desenhar pixels) |
| `cpu/cyclone/` | Núcleo 68000 usado no DS (assembly ARM) |
| `cpu/musashi/` | Núcleo 68000 em C, usado como referência nos testes no PC |
| `nds/source/` | O ARM9: laço principal, ajustes no jogo e o renderizador do DS (`render.c`) |
| `nds/arm7/source/` | O ARM7: Z80, YM2612, PSG e a mixagem do som |
| `tools/montador/` | O montador (página que junta a ROM ao `.nds`) |
| `tools/dscredit/` | Gera o crédito do port nos créditos finais (`ds_credit.h`) |

## Créditos e licenças

- **Port para DS:** Repliroid do Futuro (Gabriel Calmon).
- **OutRunners** © SEGA 1994. Este projeto não é afiliado à SEGA.

Componentes de terceiros, cada um com a sua licença:

| Componente | Autor | Licença |
|---|---|---|
| Cyclone 68000 (`cpu/cyclone/`) | Dave / notaz | GPLv2 ou licença MAME (ver `Cyclone_License.txt`, `License-GPLv2.txt`) |
| Musashi (`cpu/musashi/`) | Karl Stenerud | MIT (no cabeçalho dos arquivos) |
| YM2612 (`nds/arm7/source/ym2612.*`, `pico/`) | do `fm.c` do MAME (Jarek Burczynski, Tatsuyuki Satoh), via PicoDrive | licença do PicoDrive/MAME, uso não comercial (`LICENSE-picodrive.txt`) |
| Z80 (`nds/arm7/source/z80*`) | Nicolas Allemand / superzazu ([z80](https://github.com/superzazu/z80)) | MIT (`LICENSE-z80.txt`) |
| Makefiles (`nds/Makefile*`) | Antonio Niño Díaz (modelo do BlocksDS) | CC0-1.0 |

Por causa da licença do YM2612 (a do PicoDrive/MAME), o projeto não pode ser vendido nem usado comercialmente.

---

## English

**OutRunners DS** is a native Nintendo DS port of OutRunners (Sega Mega Drive / Genesis, SEGA 1994) by Repliroid do Futuro (Gabriel Calmon). Instead of the split screen, each car gets its own DS screen: player 1 on top, the computer's car at the bottom.

The game's ROM is **not included**. Open the [OutRunners DS builder](https://vrepliroidv.github.io/OutrunnersDS/montador.html) (or this repository's `montador.html`) in a browser and pick your own OutRunners ROM. It is only read locally. The page then gives you the `.nds` to play on a DS/DSi flashcart or in an emulator. To build from source, see "Como compilar" above (BlocksDS + arm-none-eabi-gcc). Third-party components and licences are listed above.

### Terms of use

- This port is shared for personal use: everyone builds their own `.nds` with their own ROM.
- **Do not modify it**, redistribute modified versions or reuse its content (code, graphics, sounds, screens) in other projects **without permission** from the author, Repliroid do Futuro.
- **Do not sell it** in any form (`.nds` files, flashcarts with the game, repro carts, bundles).
- Do not share the `.nds` with the ROM inside.
- To share it, please link to this page instead of re-uploading the files.
- Want to make something based on it? Ask first.
- The third-party components (listed above) keep their own licences.
