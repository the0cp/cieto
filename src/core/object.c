#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#include "mem.h"
#include "object.h"
#include "value.h"
#include "hashtable.h"
#include "vm.h"

static ObjectString* allocString(VM* vm, ObjectString* buffer, int len, uint64_t hash){
    // An incoming buffer is outside GC accounting until this resize.
    ObjectString* str = (ObjectString*)reallocate(vm, buffer, 0, sizeof(ObjectString) + len + 1);
    
    str->obj.type = OBJECT_STRING;
    str->obj.isMarked = false;
    str->length = len;
    str->hash = hash;
    str->chars[len] = '\0';
    str->obj.next = vm->objects;
    vm->objects = (Object*)str;

    return str;
}

static ObjectString* internString(VM* vm, const char* chars, int len, ObjectString* buffer){
    uint64_t hash = hashString(chars, len, vm->hash_seed);

    const Entry* entry = tableFindString(vm, &vm->strings, chars, len, hash);
    if(entry != NULL){
        free(buffer);
        return AS_STRING(entry->key);
    }

    bool copy = buffer == NULL;
    ObjectString* str = allocString(vm, buffer, len, hash);
    if(copy){
        memcpy(str->chars, chars, len);
    }
    push(vm, OBJECT_VAL(str));
    tableSet(vm, &vm->strings, OBJECT_VAL(str), NULL_VAL);
    pop(vm);

    return str;
}

ObjectString* copyString(VM* vm, const char* chars, int len){
    return internString(vm, chars, len, NULL);
}

ObjectString* adoptString(VM* vm, ObjectString* buffer, int len){
    return internString(vm, buffer->chars, len, buffer);
}

ObjectString* adoptStringRaw(VM* vm, ObjectString* buffer, int len){
    return allocString(vm, buffer, len, 0);
}

ObjectString* takeString(VM* vm, char* chars, int length){
    ObjectString* string = copyString(vm, chars, length);
    reallocate(vm, chars, length + 1, 0);
    return string;
}

ObjectString* newStringRaw(VM* vm, int len){
    return allocString(vm, NULL, len, 0);
}

ObjectString* copyStringRaw(VM* vm, const char* chars, int len){
    ObjectString* str = newStringRaw(vm, len);
    memcpy(str->chars, chars, len);
    return str;
}

ObjectString* concatStringsRaw(VM* vm, const Value* parts, int count){
    size_t length = 0;
    for(int i = 0; i < count; i++){
        size_t partLength = AS_STRING(parts[i])->length;
        if(partLength > (size_t)INT_MAX - length){
            return NULL;
        }
        length += partLength;
    }

    ObjectString* result = newStringRaw(vm, (int)length);
    char* dest = result->chars;

    for(int i = 0; i < count; i++){
        ObjectString* part = AS_STRING(parts[i]);
        memcpy(dest, part->chars, part->length);
        dest += part->length;
    }

    return result;
}

ObjectStringBuilder* newStringBuilder(VM* vm){
    ObjectStringBuilder* builder = (ObjectStringBuilder*)reallocate(
        vm,
        NULL,
        0,
        sizeof(ObjectStringBuilder)
    );

    builder->obj.type = OBJECT_STRING_BUILDER;
    builder->obj.isMarked = false;
    builder->length = 0;
    builder->capacity = 0;
    builder->chars = NULL;

    builder->obj.next = vm->objects;
    vm->objects = (Object*)builder;
    return builder;
}

ObjectList* newList(VM* vm, int capacity){
    // A growing list cannot release inline storage, so keep large buffers separate.
    uint8_t slots = capacity > 0 && capacity <= UINT8_MAX ? (uint8_t)capacity : 0;
    size_t bytes = sizeof(ObjectList) + slots * sizeof(Value);
    ObjectList* list = reallocate(vm, NULL, 0, bytes);
    list->obj.type = OBJECT_LIST;
    list->obj.isMarked = false;
    list->obj.inlineSlots = slots;
    list->count = 0;
    list->capacity = slots;
    list->items = slots ? list->storage : NULL;

    list->obj.next = vm->objects;
    vm->objects = (Object*)list;

    if(capacity > slots){
        push(vm, OBJECT_VAL(list));
        list->items = GROW_ARRAY(vm, Value, NULL, 0, capacity);
        list->capacity = capacity;
        pop(vm);
    }
    return list;
}

void growList(VM* vm, ObjectList* list, int extra){
    size_t needed = (size_t)list->count + extra;
    size_t capacity = GROW_CAPACITY((size_t)list->capacity);
    if(capacity < needed || capacity > INT_MAX) capacity = needed;
    if(capacity > INT_MAX || capacity > SIZE_MAX / sizeof(Value)){
        raiseVMError(vm, VM_RUNTIME_ERROR, "List is too large.");
    }
    if(list->items == list->storage){
        Value* items = GROW_ARRAY(vm, Value, NULL, 0, capacity);
        memcpy(items, list->items, list->count * sizeof(Value));
        list->items = items;
    }else{
        list->items = GROW_ARRAY(vm, Value, list->items, list->capacity, capacity);
    }
    list->capacity = (int)capacity;
}

ObjectMap * newMap(VM* vm){
    ObjectMap* map = (ObjectMap*)reallocate(vm, NULL, 0, sizeof(ObjectMap));
    map->obj.type = OBJECT_MAP;
    map->obj.isMarked = false;
    initHashTable(&map->table);

    map->obj.next = vm->objects;
    vm->objects = (Object*)map;
    return map;
}

ObjectFunc* newFunction(VM* vm){
    ObjectFunc* func = (ObjectFunc*)reallocate(vm, NULL, 0, sizeof(ObjectFunc));
    func->obj.type = OBJECT_FUNC;
    func->obj.isMarked = false;
    func->arity = 0;
    func->upvalueCnt = 0;
    func->name = NULL;
    func->srcName = NULL;
    func->type = TYPE_SCRIPT;
    func->fieldOwner = NULL;
    initChunk(&func->chunk);

    func->obj.next = vm->objects;
    vm->objects = (Object*)func;
    return func;
}

ObjectCFunc* newHostCFunc(VM* vm, CFunc adapter, HostCFunc hostFunc, void* userData){
    ObjectCFunc* cfunc = (ObjectCFunc*)reallocate(vm, NULL, 0, sizeof(ObjectCFunc));

    cfunc->obj.type = OBJECT_CFUNC;
    cfunc->obj.isMarked = false;

    cfunc->func = adapter;
    cfunc->hostFunc = hostFunc;
    cfunc->userData = userData;

    cfunc->obj.next = vm->objects;
    vm->objects = (Object*)cfunc;

    return cfunc;
}

ObjectCFunc* newCFunc(VM* vm, CFunc func){
    return newHostCFunc(vm, func, NULL, NULL);
}

ObjectModule* newModule(VM* vm, ObjectString* name, ObjectString* path, ModuleKind kind){
    ObjectModule* module = (ObjectModule*)reallocate(vm, NULL, 0, sizeof(ObjectModule));
    module->obj.type = OBJECT_MODULE;
    module->obj.isMarked = false;
    module->vm = vm;
    module->name = name;
    module->path = path;
    module->kind = kind;
    module->status = MODULE_LOADING;
    initGlobalEnv(&module->members);
    
    module->obj.next = vm->objects;
    vm->objects = (Object*)module;

    return module;
}

ObjectUpvalue* newUpvalue(VM* vm, Value* slot){
    ObjectUpvalue* upvalue = (ObjectUpvalue*)reallocate(vm, NULL, 0, sizeof(ObjectUpvalue));
    upvalue->obj.type = OBJECT_UPVALUE;
    upvalue->obj.isMarked = false;
    upvalue->location = slot;   // value on stack
    upvalue->closed = NULL_VAL;
    upvalue->next = NULL;

    upvalue->obj.next = vm->objects;
    vm->objects = (Object*)upvalue;
    return upvalue;
}

ObjectClosure* newClosure(VM* vm, ObjectFunc* func, GlobalEnv* globals){
    size_t size = sizeof(ObjectClosure) + sizeof(ObjectUpvalue*) * func->upvalueCnt;
    ObjectClosure* closure = (ObjectClosure*)reallocate(vm, NULL, 0, size);

    closure->obj.type = OBJECT_CLOSURE;
    closure->obj.isMarked = false;
    closure->func = func;
    closure->globals = globals;
    closure->upvalueCnt = func->upvalueCnt;

    for(int i = 0; i < func->upvalueCnt; i++){
        closure->upvalues[i] = NULL;
    }

    closure->obj.next = vm->objects;
    vm->objects = (Object*)closure;

    return closure;
}

ObjectClass* newClass(VM* vm, ObjectString* name){
    ObjectClass* klass = (ObjectClass*)reallocate(vm, NULL, 0, sizeof(ObjectClass));
    klass->obj.type = OBJECT_CLASS;
    klass->obj.isMarked = false;
    klass->obj.next = vm->objects;
    vm->objects = (Object*)klass;

    klass->name = name;
    initHashTable(&klass->methods);
    initHashTable(&klass->fieldSlots);
    initValueArray(&klass->fieldDefaults);
    klass->initializer = NULL_VAL;

    return klass;
}

int classGetFieldSlot(VM* vm, ObjectClass* klass, ObjectString* name){
    Value slot;
    if(!tableGet(vm, &klass->fieldSlots, OBJECT_VAL(name), &slot)){
        return -1;
    }
    return (int)AS_NUM(slot);
}

static bool classHasMember(VM* vm, ObjectClass* klass, ObjectString* name){
    Value ignored;
    Value key = OBJECT_VAL(name);
    return tableGet(vm, &klass->fieldSlots, key, &ignored) ||
           tableGet(vm, &klass->methods, key, &ignored);
}

bool classAddField(VM* vm, ObjectClass* klass, ObjectString* name, Value value){
    if(classHasMember(vm, klass, name)){
        return false;
    }

    int slot = (int)klass->fieldDefaults.count;
    writeValueArray(vm, &klass->fieldDefaults, value);
    tableSet(vm, &klass->fieldSlots, OBJECT_VAL(name), NUM_VAL(slot));
    return true;
}

bool classAddMethod(VM* vm, ObjectClass* klass, ObjectString* name, Value method){
    if(classHasMember(vm, klass, name)){
        return false;
    }

    tableSet(vm, &klass->methods, OBJECT_VAL(name), method);
    if(name == vm->initString){
        klass->initializer = method;
    }
    return true;
}

ObjectInstance* newInstance(VM* vm, ObjectClass* klass){
    size_t fieldBytes = sizeof(Value) * klass->fieldDefaults.count;
    ObjectInstance* instance = reallocate(vm, NULL, 0, sizeof(ObjectInstance) + fieldBytes);
    instance->obj.type = OBJECT_INSTANCE;
    instance->obj.isMarked = false;
    instance->klass = klass;
    instance->fieldCount = klass->fieldDefaults.count;

    if(fieldBytes > 0){
        memcpy(instance->fields, klass->fieldDefaults.values, fieldBytes);
    }

    instance->obj.next = vm->objects;
    vm->objects = (Object*)instance;

    return instance;
}

bool instanceGetField(VM* vm, ObjectInstance* instance, ObjectString* name, Value* value){
    int slot = classGetFieldSlot(vm, instance->klass, name);
    if(slot >= 0 && (size_t)slot < instance->fieldCount){
        *value = instance->fields[slot];
        return true;
    }
    return false;
}

ObjectBoundMethod* newBoundMethod(VM* vm, Value receiver, Object* method){
    ObjectBoundMethod* bound = (ObjectBoundMethod*)reallocate(vm, NULL, 0, sizeof(ObjectBoundMethod));
    bound->obj.type = OBJECT_BOUND_METHOD;
    bound->obj.isMarked = false;

    bound->obj.next = vm->objects;
    vm->objects = (Object*)bound;
    
    bound->receiver = receiver;
    bound->method = method;

    return bound;
}

ObjectFile* newFile(VM* vm, FILE* file){
    ObjectFile* fileObj = (ObjectFile*)reallocate(vm, NULL, 0, sizeof(ObjectFile));
    fileObj->obj.type = OBJECT_FILE;
    fileObj->obj.isMarked = false;
    fileObj->handle = file;
    
    fileObj->obj.next = vm->objects;
    vm->objects = (Object*)fileObj;
    return fileObj;
}

int closeFile(ObjectFile* file){
    FILE* handle = file->handle;
    file->handle = NULL;
    if(!handle || handle == stdin) return 0;
    return fclose(handle);
}

ObjectIterator* newIterator(VM* vm, Value receiver){
    ObjectIterator* iterator = (ObjectIterator*)reallocate(vm, NULL, 0, sizeof(ObjectIterator));
    iterator->obj.type = OBJECT_ITERATOR;
    iterator->obj.isMarked = false;
    iterator->receiver = receiver;
    iterator->current = EMPTY_VAL;
    iterator->index = 0;

    iterator->obj.next = vm->objects;
    vm->objects = (Object*)iterator;
    return iterator;
}

void freeObject(VM* vm, Object* object){
    switch(object->type){
        case OBJECT_STRING:{
            ObjectString* string = (ObjectString*)object;
            reallocate(vm, object, sizeof(ObjectString) + string->length + 1, 0);
            break;
        }
        case OBJECT_LIST:{
            ObjectList* list = (ObjectList*)object;
            if(list->items != list->storage){
                FREE_ARRAY(vm, Value, list->items, list->capacity);
            }
            reallocate(vm, object, sizeof(ObjectList) + object->inlineSlots * sizeof(Value), 0);
            break;
        }
        case OBJECT_MAP:{
            ObjectMap* map = (ObjectMap*)object;
            freeHashTable(vm, &map->table);
            reallocate(vm, map, sizeof(ObjectMap), 0);
            break;
        }
        case OBJECT_FUNC:{
            ObjectFunc* func = (ObjectFunc*)object;
            freeChunk(vm, &func->chunk);
            reallocate(vm, object, sizeof(ObjectFunc), 0);
            break;
        }
        case OBJECT_CFUNC:{
            reallocate(vm, object, sizeof(ObjectCFunc), 0);
            break;
        }
        case OBJECT_MODULE:{
            ObjectModule* module = (ObjectModule*)object;
            freeGlobalEnv(vm, &module->members);
            reallocate(vm, module, sizeof(ObjectModule), 0);
            break;
        }
        case OBJECT_CLOSURE:{
            ObjectClosure* closure = (ObjectClosure*)object;
            size_t size = sizeof(ObjectClosure) + sizeof(ObjectUpvalue*) * closure->upvalueCnt;
            reallocate(vm, object, size, 0);
            break;
        }
        case OBJECT_UPVALUE:{
            reallocate(vm, object, sizeof(ObjectUpvalue), 0);
            break;
        }
        case OBJECT_CLASS:{
            ObjectClass* klass = (ObjectClass*)object;
            freeHashTable(vm, &klass->methods);
            freeHashTable(vm, &klass->fieldSlots);
            freeValueArray(vm, &klass->fieldDefaults);
            reallocate(vm, object, sizeof(ObjectClass), 0);
            break;
        }
        case OBJECT_INSTANCE:{
            ObjectInstance* instance = (ObjectInstance*)object;
            size_t size = sizeof(ObjectInstance) + sizeof(Value) * instance->fieldCount;
            reallocate(vm, object, size, 0);
            break;
        }
        case OBJECT_BOUND_METHOD:{
            reallocate(vm, object, sizeof(ObjectBoundMethod), 0);
            break;
        }
        case OBJECT_FILE:{
            closeFile((ObjectFile*)object);
            reallocate(vm, object, sizeof(ObjectFile), 0);
            break;
        }
        case OBJECT_ITERATOR:{
            reallocate(vm, object, sizeof(ObjectIterator), 0);
            break;
        }
        case OBJECT_STRING_BUILDER:{
            ObjectStringBuilder* builder = (ObjectStringBuilder*)object;
            if(builder->chars != NULL){
                reallocate(vm, builder->chars, (size_t)builder->capacity + 1, 0);
            }
            reallocate(vm, object, sizeof(ObjectStringBuilder), 0);
            break;
        }
    }
}

void freeObjects(VM* vm){
    Object* object = vm->objects;
    while(object != NULL){
        Object* next = object->next;
        freeObject(vm, object);
        object = next;
    }
}

void objectWrite(Value value, Writer* writer){
    switch(OBJECT_TYPE(value)){
        case OBJECT_STRING:
            writerW(writer, AS_STRING(value)->chars, (size_t)AS_STRING(value)->length);
            break;

        case OBJECT_LIST:{
            ObjectList* list = AS_LIST(value);

            writerWCString(writer, "[");

            for(int i = 0; i < list->count; i++){
                valueWrite(list->items[i], writer);

                if(i < list->count - 1){
                    writerWCString(writer, ", ");
                }
            }

            writerWCString(writer, "]");
            break;
        }

        case OBJECT_MAP:
            writerWCString(writer, "{map}");
            break;

        case OBJECT_FUNC:
            if(AS_FUNC(value)->name == NULL){
                writerWCString(writer, "<script>");
            }else{
                writerWFormat(writer, "<fn %s>", AS_FUNC(value)->name->chars);
            }
            break;

        case OBJECT_CFUNC:
            writerWCString(writer, "<cfunc>");
            break;

        case OBJECT_MODULE:
            writerWFormat(writer, "<module '%s'>", AS_MODULE(value)->name->chars);
            break;

        case OBJECT_CLOSURE:
            if(AS_CLOSURE(value)->func->name == NULL){
                writerWCString(writer, "<script>");
            }else{
                writerWFormat(writer, "<fn %s>", AS_CLOSURE(value)->func->name->chars);
            }
            break;

        case OBJECT_UPVALUE:
            writerWCString(writer, "<upvalue>");
            break;

        case OBJECT_CLASS:
            writerWFormat(writer, "<class %s>", AS_CLASS(value)->name->chars);
            break;

        case OBJECT_INSTANCE:
            writerWFormat(writer, "<instance of %s>", AS_INSTANCE(value)->klass->name->chars);
            break;

        case OBJECT_BOUND_METHOD:{
            ObjectBoundMethod* bound = AS_BOUND_METHOD(value);

            if(bound->method->type == OBJECT_CLOSURE){
                ObjectClosure* closure = (ObjectClosure*)bound->method;
                writerWFormat(writer, "<bound method %s>", closure->func->name->chars);
            }else{
                writerWCString(writer, "<bound native method>");
            }

            break;
        }

        case OBJECT_FILE:
            writerWFormat(writer, "<file '%s'>", AS_FILE(value)->handle ? "open" : "closed");
            break;

        case OBJECT_ITERATOR:
            writerWCString(writer, "<iterator>");
            break;

        case OBJECT_STRING_BUILDER:
            writerWCString(writer, "<string builder>");
            break;
    }
}
