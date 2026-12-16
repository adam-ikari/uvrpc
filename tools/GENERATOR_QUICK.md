# UVRPC Code Generator — Quick Guide

One-shot RPC code generation tool (`tools/uvrpcc.py`). Full documentation: [UVRPCC.md](UVRPCC.md).

## Quick start

### Running

```bash
# Run directly from source (requires Python >= 3.8 + Jinja2)
pip install jinja2
python3 tools/uvrpcc.py schema/rpc.fbs -o generated

# Or install via pyproject and use the console entry point
pip install -e .
uvrpc-gen schema/rpc.fbs -o generated
```

### Packaging as a standalone executable (optional)

```bash
pip install pyinstaller
cd tools && pyinstaller uvrpcc.spec --onefile
./tools/dist/uvrpc-gen --help
```

### Options

```
uvrpc-gen [OPTIONS] SCHEMA

  --flatcc PATH       path to the flatcc compiler (auto-detected under deps/flatcc/bin when omitted)
  -o, --output DIR    output directory (default: generated)
  -t, --templates DIR template directory (default: tools/templates)
```

## Schema format

```flatbuffers
namespace myapp;

table AddRequest {
    a: int32;
    b: int32;
}

table AddResponse {
    result: int32;
}

// Server/Client mode
rpc_service MathService {
    Add(AddRequest):AddResponse;
}

// Broadcast mode (service name contains "Broadcast")
rpc_service NewsBroadcastService {
    PublishNews(NewsPublishRequest):NewsPublishResponse;
}
```

## Generated files

```
generated/
├── myapp_math_api.h                  # API header
├── myapp_math_rpc_common.h/.c        # shared definitions/utilities
├── myapp_math_server_stub.c          # server stub
├── myapp_math_client.c               # client
├── myapp_builder.h / myapp_reader.h  # FlatCC serialization
```

Broadcast mode generates `{ns}_{service}_api.h`, `_broadcast_publisher.c`, `_broadcast_subscriber.c`.

## Compiling the generated code

```bash
gcc -o server \
    myapp_math_server_stub.c myapp_math_rpc_common.c \
    -Igenerated -Iinclude \
    -Ldist/lib -l:libuvrpc_full.a -lpthread -lm -lrt

gcc -o client \
    myapp_math_client.c myapp_math_rpc_common.c \
    -Igenerated -Iinclude \
    -Ldist/lib -l:libuvrpc_full.a -lpthread -lm -lrt
```

`libuvrpc_full.a` already merges libuv/flatcc/mimalloc, so there is no need to link `-luv -lmimalloc` separately.

## FAQ

**Q: Do I need Python?**
A: Yes to run from source or with `pip install`; the PyInstaller executable does not.

**Q: Do I need FlatCC?**
A: The generator invokes flatcc automatically (run `./scripts/setup_deps.sh` first to build it into `deps/flatcc/bin`, or point at it with `--flatcc`).

**Q: Which transports are supported?**
A: TCP, UDP, IPC, INPROC (in-process), SAMELOOP.

**Q: Is broadcast mode supported?**
A: Yes, just include "Broadcast" in the service name.

## More information

- Full generator documentation: `tools/UVRPCC.md`
- Quick build: `./quickstart.sh`
- Build and install: `docs/build-install.md`
