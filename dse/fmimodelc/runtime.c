// Copyright 2024 Robert Bosch GmbH
//
// SPDX-License-Identifier: Apache-2.0

#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <dse/clib/util/yaml.h>
#include <dse/fmu/fmu.h>
#include <dse/fmimodelc/fmimodelc.h>
#include <dse/modelc/runtime.h>
#include <dse/modelc/schema.h>


#define ARRAY_SIZE(x) (sizeof(x) / sizeof(x[0]))


static SchemaSignalObject* __signal_match;
static const char*         __signal_match_name;


static void _log(const char* format, ...)
{
    printf("ModelCFmu: ");
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}


static int _signal_group_match_handler(
    ModelInstanceSpec* model_instance, SchemaObject* object)
{
    uint32_t index = 0;

    /* Enumerate over the signals. */
    SchemaSignalObject* so;
    do {
        so = schema_object_enumerator(model_instance, object, "spec/signals",
            &index, schema_signal_object_generator);
        if (so == NULL) break;
        if (strcmp(so->signal, __signal_match_name) == 0) {
            __signal_match = so; /* Caller to free. */
            return 0;
        }
        free(so);
    } while (1);

    return 0;
}


typedef struct BinaryIndex {
    FmuSignalVectorIndex index; /* Must be first, freed by the owning index. */
    FmuSignalVector      sv;
} BinaryIndex;


static FmuSignalVectorIndex* _binary_index_make(SignalVector* sv, uint32_t idx)
{
    /* The FMU layer expects an FmuSignalVector, map from SignalVector. */
    BinaryIndex* b = calloc(1, sizeof(BinaryIndex));

    /* Shallow copy. */
    b->sv.deep_copy = false;
    b->sv.count = sv->count;
    b->sv.signal = sv->signal;
    b->sv.scalar = sv->scalar;
    b->sv.binary = sv->binary;
    b->sv.length = sv->length;
    b->sv.buffer_size = sv->buffer_size;
    b->index.sv = &b->sv;
    b->index.vi = idx;
    return &b->index;
}


static const char** _signal_annotation_list(ModelInstanceSpec* mi,
    SignalVector* sv, const char* signal, const char* name)
{
    /* Set the search vars. */
    __signal_match = NULL;
    __signal_match_name = signal;

    /* Select and handle the schema objects. */
    SchemaObjectSelector* selector = NULL;
    SchemaLabel*          labels = calloc(2, sizeof(SchemaLabel));
    memcpy(labels,
        (SchemaLabel[]){
            {
                .name = MODEL_RUNTIME_VIRTUAL_MODEL_NAME_LABEL,
                .value = mi->name,
            },
            {
                .name = MODEL_RUNTIME_VIRTUAL_CHANNEL_NAME_LABEL,
                .value = sv->name,
            },
        },
        2 * sizeof(SchemaLabel));
    selector = calloc(1, sizeof(SchemaObjectSelector));
    *selector = (SchemaObjectSelector){
        .kind = "SignalGroup",
        .labels = labels,
        .labels_len = 2,
        .data = mi,
    };
    schema_object_search(mi, selector, _signal_group_match_handler);
    schema_release_selector(selector);

    /* Look for the annotation. */
    if (__signal_match) {
        const char** v = NULL;
        YamlNode*    a_node =
            dse_yaml_find_node(__signal_match->data, "annotations");
        if (a_node) {
            v = dse_yaml_get_array(a_node, name, NULL);
        }
        free(__signal_match);
        __signal_match = NULL;
        return v;
    }

    return NULL;
}


void fmimodelc_index_scalar_signals(FmuInstanceData* fmu)
{
    assert(fmu);
    RuntimeModelDesc* m = fmu->data;
    assert(m);

    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    if (vm == NULL || vm->model_desc == NULL) {
        _log("Error, Index scalar signals failed, no Virtual Model instance.");
        return;
    }

    for (SignalVector* sv = vm->model_desc->sv; sv && sv->name; sv++) {
        if (sv->is_binary == true) continue;

        for (uint32_t i = 0; i < sv->count; i++) {
            double* scalar = &sv->scalar[i];

            /* Value Reference. */
            const char* vref =
                signal_annotation(sv, i, "fmi_variable_vref", NULL);
            if (vref == NULL) continue;

            /* Index based on causality. */
            const char* causality =
                signal_annotation(sv, i, "fmi_variable_causality", NULL);
            uint32_t vr = (uint32_t)strtoul(vref, NULL, 10);
            if (strcmp(causality, "output") == 0) {
                fmu_variable_add(&fmu->variables.scalar.output, vr, scalar);
            } else if (strcmp(causality, "input") == 0) {
                fmu_variable_add(&fmu->variables.scalar.input, vr, scalar);
            }
        }
    }
    vector_sort(&fmu->variables.scalar.input);
    vector_sort(&fmu->variables.scalar.output);
    _log("  Scalar: input=%u, output=%u",
        (uint32_t)vector_len(&fmu->variables.scalar.input),
        (uint32_t)vector_len(&fmu->variables.scalar.output));
}


void fmimodelc_index_binary_signals(FmuInstanceData* fmu)
{
    assert(fmu);
    RuntimeModelDesc* m = fmu->data;
    assert(m);

    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    if (vm == NULL || vm->model_desc == NULL) {
        _log("Error, Index binary signals failed, no Virtual Model instance.");
        return;
    }

    for (SignalVector* sv = vm->model_desc->sv; sv && sv->name; sv++) {
        if (sv->is_binary == false) continue;

        for (uint32_t i = 0; i < sv->count; i++) {
            /* Value Reference. */
            const char* vref =
                signal_annotation(sv, i, "fmi_variable_vref", NULL);
            if (vref == NULL) continue;

            /* Index according to bus topology. */
            // dse.standards.fmi-ls-bus-topology.rx_vref: [2,4,6,8]
            const char** rx_list = _signal_annotation_list(sv->mi, sv,
                sv->signal[i], "dse.standards.fmi-ls-bus-topology.rx_vref");
            if (rx_list) {
                for (size_t j = 0; rx_list[j]; j++) {
                    /* Value Reference for the RX variable. */
                    const char* rx_vref = rx_list[j];

                    /* Complete the index entry. */
                    fmu_variable_add(&fmu->variables.binary.rx,
                        (uint32_t)strtoul(rx_vref, NULL, 10),
                        _binary_index_make(sv, i));
                }
                free(rx_list);
            }

            // dse.standards.fmi-ls-bus-topology.tx_vref: [3,5,7,9]
            const char** tx_list = _signal_annotation_list(sv->mi, sv,
                sv->signal[i], "dse.standards.fmi-ls-bus-topology.tx_vref");
            if (tx_list) {
                for (size_t j = 0; tx_list[j]; j++) {
                    /* Value Reference for the TX variable. */
                    const char* tx_vref = tx_list[j];

                    /* Complete the index entry. */
                    fmu_variable_add(&fmu->variables.binary.tx,
                        (uint32_t)strtoul(tx_vref, NULL, 10),
                        _binary_index_make(sv, i));
                }
                free(tx_list);
            }
        }
    }
    vector_sort(&fmu->variables.binary.rx);
    vector_sort(&fmu->variables.binary.tx);
    _log("  Binary: rx=%u, tx=%u",
        (uint32_t)vector_len(&fmu->variables.binary.rx),
        (uint32_t)vector_len(&fmu->variables.binary.tx));
}


void fmimodelc_index_text_encoding(FmuInstanceData* fmu)
{
    assert(fmu);
    RuntimeModelDesc* m = fmu->data;
    assert(m);

    // dse.standards.fmi-ls-binary-to-text.encoding: ascii85

    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    if (vm == NULL || vm->model_desc == NULL) {
        _log("Error, Index text encoding failed, no Virtual Model instance.");
        return;
    }

    for (SignalVector* sv = vm->model_desc->sv; sv && sv->name; sv++) {
        if (sv->is_binary == false) continue;

        for (uint32_t i = 0; i < sv->count; i++) {
            /* Value Reference. */
            const char* _ = signal_annotation(sv, i, "fmi_variable_vref", NULL);
            if (_ == NULL) continue;

            /* Encoding. */
            const char* encoding = signal_annotation(
                sv, i, "dse.standards.fmi-ls-binary-to-text.encoding", NULL);
            if (strcmp(encoding, "ascii85") != 0) continue;

            /* Index, all with same encoding (for now). */
            // dse.standards.fmi-ls-binary-to-text.vref: [[2,3,4,5,6,7,8,9]
            const char** vref_list = _signal_annotation_list(sv->mi, sv,
                sv->signal[i], "dse.standards.fmi-ls-binary-to-text.vref");
            if (vref_list) {
                for (size_t j = 0; vref_list[j]; j++) {
                    /* Value Reference for the RX variable. */
                    uint32_t vr = (uint32_t)strtoul(vref_list[j], NULL, 10);

                    /* Encoding. */
                    fmu_variable_add(&fmu->variables.binary.encode_func, vr,
                        dse_ascii85_encode);
                    fmu_variable_add(&fmu->variables.binary.decode_func, vr,
                        dse_ascii85_decode);
                }
                free(vref_list);
            }
        }
    }
    vector_sort(&fmu->variables.binary.encode_func);
    vector_sort(&fmu->variables.binary.decode_func);
    _log("  Encoding: enc=%u, dec=%u",
        (uint32_t)vector_len(&fmu->variables.binary.encode_func),
        (uint32_t)vector_len(&fmu->variables.binary.decode_func));
}


static int envar_iterator(void* value, void* key)
{
    _log(
        "  set envar: name=%s, value=%s", (const char*)key, (const char*)value);
    fmimodelc_setenv((const char*)key, (const char*)value);
    return 0;
}

void fmimodelc_set_model_env(RuntimeModelDesc* m)
{
    HashMap envars;
    hashmap_init(&envars);
    YamlNode* env_node = NULL;

    /* Envars from : stack/spec/runtime/env */
    env_node = dse_yaml_find_node(m->model.sim->spec, "spec/runtime/env");
    if (env_node && hashmap_number_keys(env_node->mapping)) {
        char**   name = hashmap_keys(&env_node->mapping);
        uint32_t count = hashmap_number_keys(env_node->mapping);
        for (size_t i = 0; i < count; i++) {
            YamlNode* value = hashmap_get(&env_node->mapping, name[i]);
            if (value->scalar) {
                hashmap_set(&envars, name[i], value->scalar);
            }
        }
        for (uint32_t _ = 0; _ < count; _++)
            free(name[_]);
        free(name);
    }

    /* Envars from : mi/runtime/env (prefix with model name). */
    for (ModelInstanceSpec* mi = m->model.sim->instance_list; mi && mi->name;
        mi++) {
        env_node = dse_yaml_find_node(mi->spec, "runtime/env");
        if (env_node && hashmap_number_keys(env_node->mapping)) {
            char**   name = hashmap_keys(&env_node->mapping);
            uint32_t count = hashmap_number_keys(env_node->mapping);
            for (size_t i = 0; i < count; i++) {
                YamlNode* value = hashmap_get(&env_node->mapping, name[i]);
                if (value->scalar) {
                    if (strcmp(mi->name, "simbus") == 0) {
                        hashmap_set(&envars, name[i], value->scalar);
                    } else {
                        /* Prefix with the model name. */
                        char buffer[100];
                        snprintf(buffer, sizeof(buffer), "%s__%s", mi->name,
                            name[i]);
                        for (int i = 0; buffer[i]; i++)
                            buffer[i] = toupper(buffer[i]);
                        hashmap_set(&envars, buffer, value->scalar);
                    }
                }
            }
            for (uint32_t _ = 0; _ < count; _++)
                free(name[_]);
            free(name);
        }
    }

    _log("Runtime Environment Variables: ");
    hashmap_kv_iterator(&envars, envar_iterator, true);
    hashmap_destroy(&envars);
}
