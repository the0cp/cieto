#include <math.h>
#include <stdio.h>
#include <string.h>

#include <cieto.h>

static int expectError(CieVM* vm, const char* name, const CieValue* arg, const char* expected){
    CieStatus status = cie_vm_call(vm, name, arg ? 1 : 0, arg, NULL);
    const char* error = cie_vm_last_error(vm);
    if(status != CIE_STATUS_RUNTIME_ERROR || !error || !strstr(error, expected)){
        fprintf(stderr, "%s expected '%s', got '%s'\n", name, expected,
                error ? error : cie_status_string(status));
        return 1;
    }
    return 0;
}

int main(void){
    CieVM* vm = cie_vm_create();
    if(!vm){
        return 1;
    }

    const char* source =
        "import \"json\";\n"
        "func decode(s) { return json.decode(s); }\n"
        "func tryDecode(s) { return json.tryDecode(s); }\n"
        "func encode(x) { return json.encode(x); }\n"
        "func key() { json.encode({1: true}); }\n"
        "func unsupported() { json.encode([decode]); }\n"
        "func cycle() { var m = {}; m[\"self\"] = [m]; json.encode(m); }\n"
        "func deep() { var x = 0; for (var i = 0; i < 129; i++) { x = [x]; } json.encode(x); }\n"
        "func arity() { json.encode(); }\n";

    if(cie_vm_eval(vm, source, "runtime_json.cies") != CIE_STATUS_OK){
        cie_vm_destroy(vm);
        return 1;
    }

    const char* invalid[] = {
        "", " \r\t\n", "null true", "tru", "FALSE", "1/*comment*/", "\v1",
        "+1", "01", "-01", "-", ".5", "1.", "1e", "1e+", "0x10", "NaN", "Infinity", "1e999",
        "[", "[1", "[1 2]", "[1,]", "{\"a\":1,}", "{1:2}", "{\"a\" 1}", "{\"a\":}",
        "\"", "\"\\", "\"\\x00\"", "\"a\nb\"", "\"\\u000\"", "\"\\u00xz\"",
        "\"\\ud800\"", "\"\\ud800\\u0041\"", "\"\\udc00\"",
        "\"\x80\"", "\"\xc0\x80\"", "\"\xe0\x80\x80\"", "\"\xed\xa0\x80\"",
        "\"\xf0\x8f\xbf\xbf\"", "\"\xf4\x90\x80\x80\"", "\"\xf5\x80\x80\x80\"", "\"\xe2\x82"
    };

    int failed = 0;
    for(size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++){
        CieValue input = cie_value_string(invalid[i], strlen(invalid[i]));
        if(expectError(vm, "decode", &input, "json.decode at byte ")){
            fprintf(stderr, "Invalid JSON case %zu\n", i);
            failed++;
        }
    }

    char deep[259];
    memset(deep, '[', 129);
    deep[129] = '0';
    memset(deep + 130, ']', 129);
    CieValue input = cie_value_string(deep, sizeof(deep));
    failed += expectError(vm, "decode", &input, "at byte 128: nesting limit");
    input = cie_value_string("null\0true", 9);
    failed += expectError(vm, "decode", &input, "at byte 4: trailing input");
    input = cie_value_string("\"\0\"", 3);
    failed += expectError(vm, "decode", &input, "at byte 1: unescaped control");
    input = cie_value_string("[\"\xc3\xa9\",]", 7);
    failed += expectError(vm, "decode", &input, "at byte 6: expected a value");
    input = cie_value_string("\xed\xa0\x80", 3);
    failed += expectError(vm, "encode", &input, "invalid UTF-8");
    input = cie_value_number(INFINITY);
    failed += expectError(vm, "encode", &input, "finite number");
    input = cie_value_number(NAN);
    failed += expectError(vm, "encode", &input, "finite number");
    input = cie_value_null();
    failed += expectError(vm, "decode", &input, "expects one string");
    failed += expectError(vm, "tryDecode", &input, "expects one string");
    failed += expectError(vm, "arity", NULL, "expects one value");
    failed += expectError(vm, "key", NULL, "map keys must be strings");
    failed += expectError(vm, "unsupported", NULL, "unsupported value");
    failed += expectError(vm, "cycle", NULL, "cyclic");
    failed += expectError(vm, "deep", NULL, "nesting limit");

    // A failed parse must leave the same VM usable for another call.
    input = cie_value_string("42", 2);
    CieValue result;
    if(cie_vm_call(vm, "decode", 1, &input, &result) != CIE_STATUS_OK ||
       result.type != CIE_VALUE_NUMBER || result.as.number != 42){
        fprintf(stderr, "JSON decoding failed after runtime errors.\n");
        failed++;
    }

    cie_vm_destroy(vm);
    return failed != 0;
}
