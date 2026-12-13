#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstddef>
#include <cstdint>

struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct FieldInfo;
struct MethodInfo;
struct Il2CppThread;

// Verified from SimRail Unity 2023.1.8f1 (IL2CPP v29.0) MethodInfo layout:
// offset 0x00 is Il2CppMethodPointer methodPointer.
struct MethodInfoHeader {
    void* methodPointer;
};

// Verified from SimRail Unity 2023.1.8f1 String__Fields:
// 0x00: klass (8), 0x08: monitor (8), 0x10: int32_t _stringLength, 0x14: uint16_t _firstChar[]
struct Il2CppStringLayout {
    void*    klass;
    void*    monitor;
    int32_t  length;
    wchar_t  chars[1];
};

struct Il2CppApi {
    using fn_domain_get             = Il2CppDomain* (*)();
    using fn_domain_get_assemblies  = const Il2CppAssembly** (*)(const Il2CppDomain* domain, size_t* size);
    using fn_assembly_get_image     = const Il2CppImage* (*)(const Il2CppAssembly* assembly);
    using fn_image_get_name         = const char* (*)(const Il2CppImage* image);
    using fn_class_from_name        = Il2CppClass* (*)(const Il2CppImage* image, const char* namespaze, const char* name);
    using fn_class_get_method_from_name = const MethodInfo* (*)(Il2CppClass* klass, const char* name, int argsCount);
    using fn_class_get_field_from_name  = FieldInfo* (*)(Il2CppClass* klass, const char* name);
    using fn_class_get_fields       = FieldInfo* (*)(Il2CppClass* klass, void** iter);
    using fn_field_get_name         = const char* (*)(FieldInfo* field);
    using fn_field_get_offset       = size_t (*)(FieldInfo* field);
    using fn_runtime_invoke         = void* (*)(const MethodInfo* method, void* obj, void** params, void** exc);

    fn_domain_get                 domain_get                 = nullptr;
    fn_domain_get_assemblies      domain_get_assemblies      = nullptr;
    fn_assembly_get_image         assembly_get_image         = nullptr;
    fn_image_get_name             image_get_name             = nullptr;
    fn_class_from_name            class_from_name            = nullptr;
    fn_class_get_method_from_name class_get_method_from_name = nullptr;
    fn_class_get_field_from_name  class_get_field_from_name  = nullptr;
    fn_class_get_fields           class_get_fields           = nullptr;
    fn_field_get_name             field_get_name             = nullptr;
    fn_field_get_offset           field_get_offset           = nullptr;
    fn_runtime_invoke             runtime_invoke             = nullptr;

    bool Resolve(HMODULE gameAssembly) {
        if (!gameAssembly) return false;
        domain_get                 = reinterpret_cast<fn_domain_get>(GetProcAddress(gameAssembly, "il2cpp_domain_get"));
        domain_get_assemblies      = reinterpret_cast<fn_domain_get_assemblies>(GetProcAddress(gameAssembly, "il2cpp_domain_get_assemblies"));
        assembly_get_image         = reinterpret_cast<fn_assembly_get_image>(GetProcAddress(gameAssembly, "il2cpp_assembly_get_image"));
        image_get_name             = reinterpret_cast<fn_image_get_name>(GetProcAddress(gameAssembly, "il2cpp_image_get_name"));
        class_from_name            = reinterpret_cast<fn_class_from_name>(GetProcAddress(gameAssembly, "il2cpp_class_from_name"));
        class_get_method_from_name = reinterpret_cast<fn_class_get_method_from_name>(GetProcAddress(gameAssembly, "il2cpp_class_get_method_from_name"));
        class_get_field_from_name  = reinterpret_cast<fn_class_get_field_from_name>(GetProcAddress(gameAssembly, "il2cpp_class_get_field_from_name"));
        class_get_fields           = reinterpret_cast<fn_class_get_fields>(GetProcAddress(gameAssembly, "il2cpp_class_get_fields"));
        field_get_name             = reinterpret_cast<fn_field_get_name>(GetProcAddress(gameAssembly, "il2cpp_field_get_name"));
        field_get_offset           = reinterpret_cast<fn_field_get_offset>(GetProcAddress(gameAssembly, "il2cpp_field_get_offset"));
        runtime_invoke             = reinterpret_cast<fn_runtime_invoke>(GetProcAddress(gameAssembly, "il2cpp_runtime_invoke"));

        return domain_get && domain_get_assemblies && assembly_get_image &&
               image_get_name && class_from_name && class_get_method_from_name &&
               class_get_field_from_name && class_get_fields &&
               field_get_name && field_get_offset && runtime_invoke;
    }
};
