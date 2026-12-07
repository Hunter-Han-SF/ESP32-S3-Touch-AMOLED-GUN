#!/bin/bash
# Renderer3d host test: pack a synthetic VAT2 and exercise the renderer.
set -e
cd "$(dirname "$0")"

python -I pack_vat2.py vat2.bin

gcc -std=gnu17 -O1 -Wall -Wextra -Werror -DRENDERER3D_HOST_TEST \
    -I stubs -I ../../main \
    ../../main/renderer3d.c \
    host_shim.c jpeg_stub.c test_main.c \
    -lpthread -lm -o renderer_test

./renderer_test vat2.bin
