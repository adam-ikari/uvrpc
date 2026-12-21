#!/usr/bin/env python3
"""
UVRPC DSL Code Generator with bundled FlatCC
Generates RPC server stubs and client code from FlatBuffers RPC DSL
"""

import os
import sys
import re
import shutil
import argparse
import subprocess
from pathlib import Path

try:
    from jinja2 import Environment, FileSystemLoader
except ImportError:
    print("Error: jinja2 is required. Install with: pip install jinja2")
    sys.exit(1)

# Try to find bundled flatcc
BUNDLED_FLATCC = None

# Field names become identifiers in the generated C (struct members, function
# parameters, locals) and the headers are consumed from C++ too. C11 plus the
# C++ keywords, so a schema that is valid FlatBuffers is refused here instead
# of producing code that does not compile.
C_KEYWORDS = frozenset("""
    auto break case char const continue default do double else enum extern
    float for goto if inline int long register restrict return short signed
    sizeof static struct switch typedef union unsigned void volatile while
    _Alignas _Alignof _Atomic _Bool _Complex _Generic _Imaginary _Noreturn
    _Static_assert _Thread_local
    alignas alignof and and_eq asm bitand bitor bool catch char8_t char16_t
    char32_t class compl concept consteval constexpr constinit const_cast
    co_await co_return co_yield decltype delete dynamic_cast explicit export
    false friend mutable namespace new noexcept not not_eq nullptr operator
    or or_eq private protected public reinterpret_cast requires static_assert
    static_cast template this thread_local throw true try typeid typename
    using virtual wchar_t xor xor_eq
""".split())

def find_bundled_flatcc():
    """Find bundled flatcc executable"""
    global BUNDLED_FLATCC
    
    # Check if running from PyInstaller bundle
    if getattr(sys, 'frozen', False):
        # Running in a PyInstaller bundle
        if hasattr(sys, '_MEIPASS'):
            bundle_dir = sys._MEIPASS
            flatcc_paths = [
                os.path.join(bundle_dir, 'flatcc'),
                os.path.join(bundle_dir, 'bin', 'flatcc'),
                os.path.join(bundle_dir, 'flatcc', 'flatcc'),
            ]
            for flatcc_path in flatcc_paths:
                if os.path.exists(flatcc_path) and os.access(flatcc_path, os.X_OK):
                    BUNDLED_FLATCC = flatcc_path
                    return flatcc_path

    # Vendored build from the source tree (scripts/setup_deps.sh installs to
    # deps/flatcc/bin); resolves for both raw-script and editable installs.
    here = os.path.dirname(os.path.abspath(__file__))
    for flatcc_path in (os.path.join(here, '..', 'deps', 'flatcc', 'bin', 'flatcc'),
                        os.path.join(here, 'deps', 'flatcc', 'bin', 'flatcc')):
        if os.path.exists(flatcc_path) and os.access(flatcc_path, os.X_OK):
            BUNDLED_FLATCC = os.path.abspath(flatcc_path)
            return BUNDLED_FLATCC

    return None

class RPCParser:
    """Parse FlatBuffers RPC DSL"""
    
    def __init__(self, schema_file):
        self.schema_file = schema_file
        self.namespace = ""
        self.services = []
        self.tables = {}
        # Names are collected before any field is parsed: a table may
        # reference a table or enum declared after it, and the type resolver
        # needs the full set to tell a schema name from a primitive.
        self.table_names = set()
        self.enum_names = set()
        # Extract schema filename without extension
        self.schema_basename = Path(schema_file).stem
        
    def parse(self):
        """Parse the schema file"""
        with open(self.schema_file, 'r') as f:
            content = f.read()
        # Strip comments before anything reads the text. Each pattern below
        # scans the whole file, so a schema documenting its own syntax inside
        # a block comment -- "rpc_service ServiceName { ... }" -- used to be
        # parsed as a real service and generate code that does not compile.
        content = re.sub(r'/\*.*?\*/', '', content, flags=re.DOTALL)
        content = re.sub(r'//[^\n]*', '', content)
        # Includes are valid FlatBuffers and flatcc follows them, but this
        # parser reads one file and assumes one namespace for every declared
        # name: a type from an included file is invisible, and the field using
        # it was reported as a struct/union field. Refuse clearly instead.
        include_match = re.search(r'^\s*include\s+"([^"]+)"\s*;', content, re.MULTILINE)
        if include_match:
            raise ValueError(
                "include '{}': uvrpcc does not follow includes; inline the "
                "tables into one schema".format(include_match.group(1)))

        # Extract namespace. Dotted namespaces are legal FlatBuffers and
        # flatcc mangles them into underscores for C (foo.bar -> foo_bar);
        # keeping the dot produced identifiers like foo.bar_Req_t, and the
        # regex not matching at all produced an empty namespace -- either way
        # the generated C did not compile.
        ns_match = re.search(r'namespace\s+([\w.]+);', content)
        if ns_match:
            self.namespace = ns_match.group(1).replace('.', '_')

        self.table_names = set(re.findall(r'table\s+(\w+)\s*\{', content))
        self.enum_names = set(re.findall(r'enum\s+(\w+)\s*:', content))
        
        # Extract tables
        table_pattern = r'table\s+(\w+)\s*\{([^}]+)\}'
        for match in re.finditer(table_pattern, content, re.DOTALL):
            table_name = match.group(1)
            fields_str = match.group(2)
            fields = self._parse_fields(fields_str)
            self.tables[table_name] = fields
        
        # Extract rpc_service definitions (standard FlatBuffers syntax)
        service_pattern = r'rpc_service\s+(\w+)\s*\{([^}]+)\}'
        seen_services = {}
        for match in re.finditer(service_pattern, content, re.DOTALL):
            service_name = match.group(1)
            # Output files are named after the lowercased service, and method
            # lookup is case-insensitive too: Foo and foo would overwrite each
            # other's files and register the same methods twice.
            key = service_name.lower()
            if key in seen_services:
                raise ValueError(
                    "service '{}' differs from '{}' only in case; names are "
                    "case-insensitive when generated and dispatched"
                    .format(service_name, seen_services[key]))
            seen_services[key] = service_name
            methods_str = match.group(2)
            methods = self._parse_methods(methods_str)
            seen_methods = {}
            for method in methods:
                mkey = method['name'].lower()
                if mkey in seen_methods:
                    raise ValueError(
                        "method '{}' in service '{}' differs from '{}' only in "
                        "case; method lookup is case-insensitive"
                        .format(method['name'], service_name, seen_methods[mkey]))
                seen_methods[mkey] = method['name']
            self.services.append({
                'name': service_name,
                'methods': methods
            })

        # A struct-array element is generated field by field, and only scalar
        # and string elements have a copy path: an array inside one would be
        # emitted as a single value, so the generated code would compile with
        # warnings and alias the response buffer. Refuse it here instead.
        for service in self.services:
            for method in service['methods']:
                for field in method['request_fields'] + method['response_fields']:
                    if not field['is_struct_array']:
                        continue
                    for element in self.tables.get(field['schema_type'], []):
                        if element['is_array']:
                            raise ValueError(
                                "field '{}[].{}': arrays inside a struct-array "
                                "element are not supported"
                                .format(field['name'], element['name']))
        
        return {
            'namespace': self.namespace,
            'schema_basename': self.schema_basename,
            'services': self.services,
            'tables': self.tables
        }
    
    def _parse_fields(self, fields_str):
        """Parse table fields"""
        fields = []
        # A field ends at a semicolon, not at a newline: a table written as
        # `table T { a: int; b: string; }` used to lose every field after the
        # first, silently generating a struct the rest of the schema disagreed
        # with.
        for chunk in re.split(r'[;\n]', fields_str):
            line = chunk.strip()
            if not line or line.startswith('//'):
                continue
            # Remove inline comments (both C /* */ and C++ //)
            line = re.sub(r'/\*.*?\*/', '', line).strip()  # Remove /* ... */
            line = re.sub(r'//.*$', '', line).strip()       # Remove // ...
            if not line:
                continue
            # Simple field parsing
            parts = line.split(':')
            if len(parts) == 2:
                field_name = parts[0].strip()
                field_type = parts[1].strip().rstrip(';')
                # A FlatBuffers default (`a: int32 = 5;`, `s: string = "x";`)
                # is not part of the type. The generated struct always carries
                # a value and the encoder always writes the field, so the
                # default is dropped rather than applied; keeping it produced
                # a member type like `int32 = 5`.
                field_type = field_type.split('=')[0].strip()

                # The field name becomes a struct member, a parameter and a
                # local variable in the generated C. A keyword there does not
                # compile (`int int;`, `uint32_t return;`), and the header is
                # included from C++ too, so C++ keywords count as well. The
                # schema itself is valid FlatBuffers -- flatcc only uses the
                # name inside accessor names -- so nothing upstream catches it.
                if field_name in C_KEYWORDS:
                    raise ValueError(
                        "field '{}': a C/C++ keyword cannot be used as a field "
                        "name; rename it (for example {}_)"
                        .format(field_name, field_name))

                # Map FlatBuffers types to C types
                type_mapping = {
                    'int32': 'int32_t',
                    'int64': 'int64_t',
                    'uint32': 'uint32_t',
                    'uint64': 'uint64_t',
                    'float': 'float',
                    'double': 'double',
                    'bool': 'bool',
                    'string': 'const char*',
                    'ubyte': 'uint8_t',
                    'byte': 'int8_t',
                    # The other spellings FlatBuffers accepts. Without them the
                    # name was passed through as the C type (`uint8 a;`), which
                    # is not C.
                    'int8': 'int8_t',
                    'uint8': 'uint8_t',
                    'int16': 'int16_t',
                    'uint16': 'uint16_t',
                    'int': 'int32_t',
                    'uint': 'uint32_t',
                    'short': 'int16_t',
                    'ushort': 'uint16_t',
                    'long': 'int64_t',
                    'ulong': 'uint64_t',
                    'float32': 'float',
                    'float64': 'double',
                }

                # Handle array types like [ubyte], [LogEntry] or [string]
                is_array = False
                is_struct_array = False
                is_string_array = False
                base = field_type
                if field_type.startswith('[') and field_type.endswith(']'):
                    is_array = True
                    base = field_type[1:-1]
                    is_struct_array = base in self.table_names
                    # A vector of strings cannot be copied by value like a
                    # scalar vector: every element points into the response
                    # buffer, which is freed before the wrapper returns. The
                    # templates duplicate each element and free it individually.
                    is_string_array = base == 'string'

                # A direct table field has no generated path: the templates
                # only know how to build and read {ns}_{T}_vec_t, so the
                # struct member was emitted with a type that is never defined
                # and the output did not compile. Refuse it the same way an
                # array inside a struct-array element is refused below.
                if base in self.table_names and not is_array:
                    raise ValueError(
                        "field '{}': a table field is only supported as a "
                        "vector; use [{}]".format(field_name, base))

                # Anything that is neither a primitive, a string, an enum nor a
                # table has no generated path: a FlatBuffers struct or union
                # field was emitted as a plain member of a type that does not
                # exist (`Vec3 pos;`, `Any payload;`), and the output did not
                # compile. Refuse it instead of passing the name through.
                if (base not in type_mapping and base not in self.table_names
                        and base not in self.enum_names):
                    raise ValueError(
                        "field '{}': unsupported type '{}' (a struct or union "
                        "field is not generated; use a table, an enum or a "
                        "primitive)".format(field_name, base))

                # Resolve the schema name to the C spellings flatcc 0.6 emits.
                # Every name declared in the schema carries the namespace, and
                # the suffix tells the constructs apart: a table is {ns}_{T}
                # in builder calls and {ns}_{T}_t as a uvrpc struct member; an
                # enum is {ns}_{E}_enum_t everywhere. Primitives map straight
                # to their C type and have no schema name at all.
                ns = self.namespace
                if base in self.table_names:
                    struct_type = '{}_{}_t'.format(ns, base)
                    flatcc_type = '{}_{}'.format(ns, base)
                elif base in self.enum_names:
                    struct_type = '{}_{}_enum_t'.format(ns, base)
                    flatcc_type = struct_type
                else:
                    struct_type = type_mapping.get(base, base)
                    flatcc_type = struct_type

                # flatcc spells the vector type after its element: primitives
                # reuse a flatbuffers_<T>_vec_t typedef from the common reader,
                # a table gets {ns}_{T}_vec_t. Templates must use this name for
                # _vec_create/_vec_at; assuming uint8 silently truncated every
                # non-byte scalar vector (FT-1).
                scalar_vec_names = {
                    'byte': 'flatbuffers_int8',
                    'ubyte': 'flatbuffers_uint8',
                    'short': 'flatbuffers_int16',
                    'ushort': 'flatbuffers_uint16',
                    'int': 'flatbuffers_int32',
                    'uint': 'flatbuffers_uint32',
                    'long': 'flatbuffers_int64',
                    'ulong': 'flatbuffers_uint64',
                    'float': 'flatbuffers_float',
                    'double': 'flatbuffers_double',
                    'bool': 'flatbuffers_uint8',
                    # The alias spellings from type_mapping. flatcc has no
                    # flatbuffers_float32/float64 typedef, so the fallback
                    # ('flatbuffers_' + base) named one that does not exist.
                    'int8': 'flatbuffers_int8',
                    'uint8': 'flatbuffers_uint8',
                    'int16': 'flatbuffers_int16',
                    'uint16': 'flatbuffers_uint16',
                    'float32': 'flatbuffers_float',
                    'float64': 'flatbuffers_double',
                }
                if not is_array:
                    flatcc_vec_type = None
                elif is_struct_array:
                    flatcc_vec_type = '{}_{}'.format(ns, base)
                elif is_string_array:
                    flatcc_vec_type = 'flatbuffers_string'
                elif base in self.enum_names:
                    # An enum is not a primitive: flatcc names its vector type
                    # after the enum ({ns}_{E}_vec_t), so 'flatbuffers_' + base
                    # named a typedef that does not exist and the generated
                    # file did not compile.
                    flatcc_vec_type = '{}_{}'.format(ns, base)
                else:
                    flatcc_vec_type = scalar_vec_names.get(base, 'flatbuffers_' + base)

                fields.append({
                    'name': field_name,
                    # C type as it appears in the user-facing struct.
                    'type': struct_type,
                    # Name the .c templates pass to flatcc ({ns}_{T}_create).
                    'flatcc_type': flatcc_type,
                    'flatcc_vec_type': flatcc_vec_type,
                    # Bare schema name, for looking a table's fields up.
                    'schema_type': base,
                    'original_type': field_type,
                    'is_array': is_array,
                    'is_struct_array': is_struct_array,
                    'is_string_array': is_string_array
                })
        # An array field brings a companion member named <field>_size. A schema
        # field of that name collides with it (`int32_t* x; size_t x_size;
        # int32_t x_size;`), which does not compile.
        names = {f['name'] for f in fields}
        for f in fields:
            if f['is_array'] and f['name'] + '_size' in names:
                raise ValueError(
                    "field '{}_size': reserved -- it is the length companion "
                    "of array field '{}'; rename one of them"
                    .format(f['name'], f['name']))

        return fields
    
    def _parse_methods(self, methods_str):
        """Parse RPC methods"""
        methods = []
        # A declaration ends at a semicolon, not at a newline: two methods
        # written on one line used to lose the second one silently (the same
        # lesson the table-field parser already learned).
        for chunk in re.split(r'[;\n]', methods_str):
            line = chunk.strip()
            if not line or line.startswith('//'):
                continue
            line = re.sub(r'//.*$', '', line).strip()
            if not line:
                continue

            # Method attributes in FlatBuffers syntax: (oneway), (stream).
            # Read them before the next step strips them, so the declaration --
            # not the name of the response table -- decides the shape.
            is_stream = '(stream)' in line
            is_oneway = '(oneway)' in line

            # Remove a trailing FlatBuffers attribute group like (stream) or
            # (oneway). The request-type parentheses are followed by ':',
            # never at the end of a declaration, so they stay.
            line = re.sub(r'\s*\([^)]*\)\s*$', '', line).strip()
            
            # Parse: MethodName(RequestType):ReturnType;
            # Format: Add(BenchmarkAddRequest):BenchmarkAddResponse;
            match = re.match(r'(\w+)\s*\(\s*(\w+)\s*\)\s*:\s*(\w+)', line)
            if match:
                method_name = match.group(1)
                request_type = match.group(2)
                return_type = match.group(3)

                # Get request fields from tables (already processed with c_type, is_array, etc.)
                request_fields = self.tables.get(request_type, [])

                # Get response fields from tables
                response_fields = self.tables.get(return_type, [])

                # A oneway method has no response frame, so its wrapper takes
                # no callback. This used to be inferred from the response type
                # name, which made renaming a table change the wire contract.

                methods.append({
                    'name': method_name,
                    'return': return_type,
                    'request': request_type,
                    'response': return_type,
                    'request_fields': request_fields,
                    'response_fields': response_fields,
                    'is_oneway': is_oneway,
                    'is_stream': is_stream
                })
        return methods

class RPCGenerator:
    """Generate RPC code from parsed schema"""
    
    def __init__(self, output_dir, template_dir):
        self.output_dir = Path(output_dir)
        self.template_dir = Path(template_dir)
        self.env = Environment(loader=FileSystemLoader(str(self.template_dir)))
        
    def generate_server_stub(self, rpc_data):
        """Generate server stub code - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
            }
            
            template = self.env.get_template('server_stub.c.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_server_stub.c".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))
    
    def generate_client_code(self, rpc_data):
        """Generate client code - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
                'rpc_data': rpc_data,  # Pass full rpc_data for struct array serialization
            }
            
            template = self.env.get_template('client.c.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_client.c".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))
    
    def generate_header(self, rpc_data):
        """Generate header file - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
            }
            
            template = self.env.get_template('api.h.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_api.h".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))
    
    def generate_common_header(self, rpc_data):
        """Generate common header file - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
                'rpc_data': rpc_data,  # Table list, so the template can tell table types from flatcc types
            }
            
            template = self.env.get_template('rpc_common.h.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_rpc_common.h".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))
    
    def generate_common_code(self, rpc_data):
        """Generate common code file - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
                'rpc_data': rpc_data,  # Pass full rpc_data for struct array serialization
            }
            
            template = self.env.get_template('rpc_common.c.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_rpc_common.c".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))

    def generate_broadcast_api(self, rpc_data):
        """Generate broadcast API header - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
            }
            
            template = self.env.get_template('broadcast_api.h.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_api.h".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))

    def generate_broadcast_publisher(self, rpc_data):
        """Generate broadcast publisher code - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
            }
            
            template = self.env.get_template('broadcast_publisher.c.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_broadcast_publisher.c".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))
    
    def generate_broadcast_subscriber(self, rpc_data):
        """Generate broadcast subscriber code - one per service"""
        for service in rpc_data['services']:
            service_data = {
                'namespace': rpc_data['namespace'],
                'schema_basename': rpc_data['schema_basename'],
                'service': service,
                'service_name_lower': service['name'].lower(),
                'service_name_upper': service['name'].upper(),
            }
            
            template = self.env.get_template('broadcast_subscriber.c.j2')
            output = template.render(**service_data)
            
            filename = "{}_{}_broadcast_subscriber.c".format(rpc_data['namespace'].lower(), service['name'].lower())
            output_path = self.output_dir / filename
            output_path.write_text(output)
            print("Generated: {}".format(output_path))

def main():
    parser = argparse.ArgumentParser(description='UVRPC DSL Code Generator')
    parser.add_argument('--flatcc', help='Path to flatcc compiler (auto-detected if not specified)')
    parser.add_argument('-o', '--output', default='generated', help='Output directory')
    parser.add_argument('-t', '--templates', default='tools/templates', help='Templates directory')
    parser.add_argument('schema', help='Schema file to process')
    
    args = parser.parse_args()

    if args.templates == parser.get_default('templates'):
        # Default is repo-layout relative; fall back to install locations so
        # the console entry point (uvrpc-gen) works outside the source tree.
        here = Path(__file__).resolve().parent
        for cand in (here / 'templates',
                     here / 'uvrpcc' / 'templates',
                     here.parent.parent / 'share' / 'uvrpcc' / 'templates'):
            if cand.is_dir():
                args.templates = str(cand)
                break
    
    # Create output directory
    output_dir = Path(args.output)
    output_dir.mkdir(parents=True, exist_ok=True)
    
    # Parse schema
    print("Parsing schema: {}".format(args.schema))
    rpc_parser = RPCParser(args.schema)
    try:
        rpc_data = rpc_parser.parse()
    except ValueError as exc:
        print("Error: {}".format(exc))
        return 1
    
    print("Found {} services:".format(len(rpc_data['services'])))
    for service in rpc_data['services']:
        print("  - {}: {} methods".format(service['name'], len(service['methods'])))

    # Broadcast mode is selected by the service name, and its templates target
    # an API the library no longer has (uvrpc_publisher_t/uvrpc_subscriber_t/
    # UVRPC_COMM_BROADCAST). Generating them wrote files that could not
    # compile, so refuse here, before flatcc or any output file.
    if any('Broadcast' in service['name'] for service in rpc_data['services']):
        print("Error: broadcast services are not supported: the broadcast "
              "templates target a removed API (uvrpc_publisher_t/uvrpc_subscriber_t). "
              "Use the uvbus broadcast API directly.")
        return 1
    
    # Determine flatcc path
    flatcc_path = args.flatcc
    
    # Try to find bundled flatcc first
    bundled_flatcc = find_bundled_flatcc()
    if bundled_flatcc:
        print("\nUsing bundled FlatCC: {}".format(bundled_flatcc))
        flatcc_path = bundled_flatcc
    
    # Fall back to provided path or system PATH
    if not flatcc_path:
        flatcc_path = shutil.which('flatcc')
        if flatcc_path:
            print("\nUsing system FlatCC: {}".format(flatcc_path))
    
    if not flatcc_path:
        print("\nError: FlatCC not found")
        print("Please specify --flatcc or ensure FlatCC is in PATH")
        print("For bundled version, ensure flatcc was packaged correctly")
        sys.exit(1)
    
    # Generate FlatBuffers code
    print("\nGenerating FlatBuffers code with flatcc...")
    result = subprocess.run(
        [flatcc_path, '-c', '-w', '-o', args.output, args.schema],
        capture_output=True,
        text=True
    )
    
    if result.returncode != 0:
        print("FlatCC error: {}".format(result.stderr))
        return 1
    
    # Generate RPC code
    print("\nGenerating RPC code with Jinja2...")
    generator = RPCGenerator(args.output, args.templates)
    
    for service in rpc_data['services']:
        if 'Broadcast' in service['name']:
            # Broadcast mode
            generator.generate_broadcast_api(rpc_data)
            generator.generate_broadcast_publisher(rpc_data)
            generator.generate_broadcast_subscriber(rpc_data)
        else:
            # Server/Client mode
            generator.generate_header(rpc_data)
            generator.generate_common_header(rpc_data)
            generator.generate_server_stub(rpc_data)
            generator.generate_client_code(rpc_data)
            generator.generate_common_code(rpc_data)
    
    print("\nCode generation complete!")
    return 0

if __name__ == '__main__':
    import shutil
    sys.exit(main())