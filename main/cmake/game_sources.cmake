# -*- coding: utf-8 -*-
# 🎮 游戏源码
set(GAME_SRCS
    "games/2048/lv_2048_game.c"
    "games/dino/lv_dino_run.c"
    "games/dino/dino_assets.c"
    "games/breakout/lv_breakout.c"
    "games/breakout/breakout_assets.c")

list(APPEND APP_INCLUDE_DIRS
    "games/2048"
    "games/dino"
    "games/breakout")
