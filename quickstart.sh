#!/bin/bash
# UVRPC quick build script

set -e

# Colors
GREEN='\033[0;32m'
BLUE='\033[0;34m'
NC='\033[0m'

echo -e "${GREEN}=== UVRPC Quick Start ===${NC}"
echo ""

cd "$(dirname "$0")"

# Check whether it is already built
if [ ! -f "dist/lib/libuvrpc.a" ]; then
    echo -e "${BLUE}1. Building dependencies...${NC}"
    ./scripts/setup_deps.sh
    echo -e "${BLUE}2. Building the UVRPC library...${NC}"
    ./build.sh
    echo -e "${GREEN}✓ UVRPC library built${NC}"
else
    echo -e "${GREEN}✓ UVRPC library already exists (skipping build; run ./build.sh clean first to rebuild)${NC}"
fi

echo ""
echo -e "${BLUE}3. Checking the code generator...${NC}"
if ! python3 -c "import jinja2" 2>/dev/null; then
    echo -e "${BLUE}   jinja2 is missing; trying to install it...${NC}"
    if ! pip install jinja2; then
        # A failed install must not abort the whole quickstart: PEP 668
        # (externally managed Python) and offline machines both land here,
        # and the build above already succeeded.
        echo -e "${YELLOW}   Could not install jinja2.${NC}"
        echo -e "${YELLOW}   Install it yourself: apt install python3-jinja2, or a venv with pip.${NC}"
    fi
fi
python3 tools/uvrpcc.py --help >/dev/null 2>&1 && \
    echo -e "${GREEN}✓ Code generator available: python3 tools/uvrpcc.py${NC}"

echo ""
echo -e "${GREEN}=== Build complete ===${NC}"
echo ""
echo "Next steps:"
echo "  1. Write a schema file (see schema/rpc.fbs)"
echo "  2. Generate code: python3 tools/uvrpcc.py schema/your_service.fbs -o generated"
echo "  3. Implement the business logic (see tools/GENERATOR_QUICK.md)"
echo "  4. Build and run (runnable examples are under examples/)"
echo ""
echo "Show help: python3 tools/uvrpcc.py --help"
echo "Quick docs: cat tools/GENERATOR_QUICK.md"
