"""Parser contracts pinned on the schemas that ship.

The C tests compile generated output for a service or two; nothing runs the
parser over the whole schema/ directory. A regression that drops a field, reads
a service out of a comment, or forgets the oneway attribute would therefore
stay invisible until someone regenerates that particular schema by hand. These
tests are cheap enough to run on every change.

Run from the repository root:  python3 -m pytest tests/python -q
"""

import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))

from uvrpcc import RPCParser  # noqa: E402  (path has to be set up first)

SCHEMAS = sorted((ROOT / 'schema').glob('*.fbs'))


def parse(path):
    return RPCParser(str(path)).parse()


def write_schema(tmp_path, text):
    path = tmp_path / 'probe.fbs'
    path.write_text(text)
    return path


@pytest.mark.parametrize('schema', SCHEMAS, ids=lambda p: p.stem)
def test_every_shipped_schema_parses(schema):
    data = parse(schema)
    assert data['namespace'], 'a schema without a namespace names nothing'
    for service in data['services']:
        assert service['name']
        for method in service['methods']:
            assert method['name'] and method['request'] and method['response']


def test_block_comment_is_not_a_service():
    # schema/rpc_api.fbs documents the syntax with "rpc_service ServiceName {"
    # inside a block comment. Before comments were stripped first, that was
    # parsed as a real service whose generated code could not compile.
    names = [s['name'] for s in parse(ROOT / 'schema/rpc_api.fbs')['services']]
    assert names == ['MathService', 'UserService', 'EchoService']


def test_oneway_comes_from_the_attribute_not_the_response_name():
    # Every LogService method returns EmptyResponse and is oneway; the shop's
    # Record also returns EmptyResponse and is oneway, while History is not.
    # Reading oneway off the response table name cannot tell those apart.
    log = parse(ROOT / 'schema/log_service.fbs')
    assert log['services']
    assert all(m['is_oneway'] for s in log['services'] for m in s['methods'])

    shop = {
        m['name']: m['is_oneway']
        for s in parse(ROOT / 'schema/shop.fbs')['services']
        for m in s['methods']
    }
    assert shop['Record'] is True
    assert shop['History'] is False


def test_enum_field_uses_the_flatcc_suffix():
    # flatcc 0.6 spells an enum field log_LogLevel_enum_t; a bare LogLevel_t is
    # the pre-fix spelling and does not exist in the generated header.
    tables = parse(ROOT / 'schema/log_service.fbs')['tables']
    level = [f for f in tables['LogEntry'] if f['name'] == 'level']
    assert level and level[0]['type'] == 'log_LogLevel_enum_t'


def test_fields_on_one_line_all_survive(tmp_path):
    # A field ends at ';', not at a newline: this table used to lose b.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table T { a: int; b: string; }\n'
        'table R { ok: bool; }\n'
        'rpc_service S { M(T):R; }\n',
    )
    fields = [f['name'] for f in parse(schema)['tables']['T']]
    assert fields == ['a', 'b']


def test_forward_declared_table_and_enum_resolve(tmp_path):
    # Names are collected before any field is parsed, so a table may reference
    # a table or enum declared after it. Tables are only supported as vectors,
    # so the forward reference is a vector element.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table First { later: [Later]; kind: Kind; }\n'
        'enum Kind:byte { A = 0 }\n'
        'table Later { value: int; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(First):Resp; }\n',
    )
    fields = {f['name']: f['type'] for f in parse(schema)['tables']['First']}
    assert fields['later'] == 'probe_Later_t'
    assert fields['kind'] == 'probe_Kind_enum_t'


def test_direct_table_field_is_refused(tmp_path):
    # The struct member would be typed {ns}_{T}_t, a typedef only emitted for
    # vector elements, and no template builds or reads a direct table field --
    # the generated C did not compile. Refused up front instead.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Inner { label: string; }\n'
        'table Req { inner: Inner; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='only supported as a vector'):
        parse(schema)


def test_struct_array_element_with_array_field_is_refused(tmp_path):
    # Only scalar and string elements have a copy path; an array inside one
    # would alias the response buffer, so the parser refuses it up front.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Item { tags: [string]; }\n'
        'table Req { items: [Item]; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='arrays inside a struct-array element'):
        parse(schema)


def test_c_keyword_field_name_is_refused(tmp_path):
    # Field names become struct members, parameters and locals in generated C
    # (`int int;`, `uint32_t return;` did not compile). The schema itself is
    # valid FlatBuffers, so only the parser can catch it.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { return: uint32; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='C/C\\+\\+ keyword'):
        parse(schema)


def test_array_size_companion_name_is_refused(tmp_path):
    # An array field x generates `T* x; size_t x_size;`. A schema field also
    # called x_size would be a duplicate member, which does not compile.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { x: [int32]; x_size: int32; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='length companion'):
        parse(schema)


def test_broadcast_service_is_refused(tmp_path, monkeypatch, capsys):
    # Selecting broadcast mode by service name is old; its templates call
    # uvrpc_publisher_create / uvrpc_subscriber_create and UVRPC_COMM_BROADCAST,
    # none of which the library has any more. The output never compiled.
    import uvrpcc

    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service BroadcastService { M(Req):Resp; }\n',
    )
    out = tmp_path / 'out'
    monkeypatch.setattr(sys, 'argv',
                        ['uvrpcc.py', str(schema), '-o', str(out)])
    assert uvrpcc.main() == 1
    assert 'broadcast services are not supported' in capsys.readouterr().out
    assert not out.exists() or not any(out.iterdir())


@pytest.mark.parametrize('decl,field_type', [
    ('struct Vec3 { x: float; }', 'Vec3'),
    ('union Any { A, B }', 'Any'),
])
def test_struct_or_union_field_is_refused(tmp_path, decl, field_type):
    # flatcc knows these types; the templates have no branch for them. The
    # struct member was emitted as `Vec3 pos;` / `Any payload;` and the output
    # did not compile.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table A { a: int; }\n'
        'table B { b: int; }\n'
        + decl + '\n'
        'table Req { f: ' + field_type + '; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='unsupported type'):
        parse(schema)


def test_dotted_namespace_is_mangled_like_flatcc(tmp_path):
    # `namespace foo.bar;` is legal FlatBuffers. flatcc names the C types
    # foo_bar_Req_table_t, so the generator must use foo_bar too -- the
    # original regex did not match the dotted form at all and the output was
    # generated with an empty namespace.
    schema = write_schema(
        tmp_path,
        'namespace foo.bar;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    assert parse(schema)['namespace'] == 'foo_bar'


def test_scalar_field_default_is_dropped(tmp_path):
    # `a: int32 = 5;` is a FlatBuffers default, not part of the type. It used to
    # end up in the member type (`int32 = 5 a;`), which does not compile.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int32 = 5; level: Kind = B; }\n'
        'enum Kind:byte { A = 0, B = 1 }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    fields = {f['name']: f['type'] for f in parse(schema)['tables']['Req']}
    assert fields['a'] == 'int32_t'
    assert fields['level'] == 'probe_Kind_enum_t'


def test_include_is_refused(tmp_path):
    # flatcc follows includes, this parser does not: it reads one file with one
    # namespace. A field using an included type was reported as a struct/union
    # field, which names the wrong cause.
    (tmp_path / 'base.fbs').write_text('namespace base;\ntable Base { v: int; }\n')
    schema = write_schema(
        tmp_path,
        'namespace main;\n'
        'include "base.fbs";\n'
        'table Req { items: [Base]; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='does not follow includes'):
        parse(schema)


def test_services_differing_only_in_case_are_refused(tmp_path):
    # Files are named after the lowercased service and dispatch is
    # case-insensitive: Foo and foo overwrite each other's output.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service Foo { Do(Req):Resp; }\n'
        'rpc_service foo { Do(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='only in case'):
        parse(schema)


def test_methods_differing_only_in_case_are_refused(tmp_path):
    # Registering both would fail at runtime: the server lowercases the name.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service S { Echo(Req):Resp; echo(Req):Resp; }\n',
    )
    with pytest.raises(ValueError, match='only in case'):
        parse(schema)


def test_methods_on_one_line_are_all_parsed(tmp_path):
    # A declaration ends at ';', not at a newline: the second method used to
    # be dropped without a word.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service S { First(Req):Resp; Second(Req):Resp; }\n',
    )
    methods = [m['name'] for m in parse(schema)['services'][0]['methods']]
    assert methods == ['First', 'Second']


def test_oneway_attribute_belongs_to_its_own_declaration(tmp_path):
    # With two declarations on one line the whole-line check marked both
    # oneway, so the second method silently lost its response.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { a: int; }\n'
        'table Resp { b: int; }\n'
        'rpc_service S { First(Req):Resp (oneway); Second(Req):Resp; }\n',
    )
    methods = parse(schema)['services'][0]['methods']
    assert methods[0]['is_oneway']
    assert not methods[1]['is_oneway']


def test_alias_vector_types_resolve_to_flatcc_names(tmp_path):
    # [float32] used to fall back to flatbuffers_float32, a typedef flatcc does
    # not define (it is flatbuffers_float), so the generated code for a response
    # vector did not compile.
    schema = write_schema(
        tmp_path,
        'namespace probe;\n'
        'table Req { xs: [float32]; ys: [int8]; }\n'
        'table Resp { ok: bool; }\n'
        'rpc_service S { M(Req):Resp; }\n',
    )
    fields = {f['name']: f for f in parse(schema)['tables']['Req']}
    assert fields['xs']['flatcc_vec_type'] == 'flatbuffers_float'
    assert fields['ys']['flatcc_vec_type'] == 'flatbuffers_int8'
