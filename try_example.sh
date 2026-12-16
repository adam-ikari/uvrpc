#!/bin/bash
# One-shot example: from schema to a runnable program

set -e

# Colors
GREEN='\033[0;32m'
BLUE='\033[0;34m'
YELLOW='\033[1;33m'
NC='\033[0m'

echo -e "${GREEN}=== UVRPC One-Shot Example ===${NC}"
echo ""

# Check the generator
if [ ! -f "tools/dist/uvrpc-gen" ]; then
    echo -e "${YELLOW}Code generator not found, building...${NC}"
    make generator-with-flatcc
fi

# Clean up old generated files
echo -e "${BLUE}Cleaning up old generated files...${NC}"
rm -rf generated/rpc_example*

# Generate code
echo -e "${BLUE}Generating code...${NC}"
./tools/dist/uvrpc-gen schema/rpc_example.fbs -o generated

echo -e "${GREEN}✓ Code generation complete${NC}"
echo ""

# Compile the example
echo -e "${BLUE}Compiling the example program...${NC}"
gcc -o dist/bin/example_server \
    generated/rpc_math_server_stub.c \
    generated/rpc_math_rpc_common.c \
    generated/rpc_builder.c \
    generated/rpc_reader.c \
    examples/rpc_user_impl.c \
    -Igenerated \
    -Iinclude \
    -Ldist/lib \
    -luvrpc -luv -lmimalloc \
    -pthread

gcc -o dist/bin/example_client \
    generated/rpc_math_client.c \
    generated/rpc_math_rpc_common.c \
    generated/rpc_builder.c \
    generated/rpc_reader.c \
    -Igenerated \
    -Iinclude \
    -Ldist/lib \
    -luvrpc -luv -lmimalloc \
    -pthread

echo -e "${GREEN}✓ Compilation complete${NC}"
echo ""

echo -e "${GREEN}=== Example program ready ===${NC}"
echo ""
echo "Terminal 1 - run the server:"
echo "  ./dist/bin/example_server"
echo ""
echo "Terminal 2 - run the client:"
echo "  ./dist/bin/example_client"
echo ""
echo "Generated files are in:"
echo "  - generated/rpc_math_api.h"
echo "  - generated/rpc_math_server_stub.c"
echo "  - generated/rpc_math_client.c"
echo "  - generated/rpc_math_rpc_common.c"
echo "  - generated/rpc_builder.h"
echo "  - generated/rpc_reader.h"
echo ""
echo "Full documentation:"
echo "  cat tools/GENERATOR_QUICK.md"