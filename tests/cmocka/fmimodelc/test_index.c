// Copyright 2024 Robert Bosch GmbH
//
// SPDX-License-Identifier: Apache-2.0

#include <dse/testing.h>
#include <dse/logger.h>
#include <dse/clib/util/yaml.h>
#include <dse/modelc/runtime.h>
#include <dse/fmimodelc/fmimodelc.h>


#define UNUSED(x)          ((void)x)
#define ARRAY_SIZE(x)      (sizeof(x) / sizeof(x[0]))

#define EXAMPLE_PATH       "../../../../dse/build/_out/examples/fmimodelc/fmi2"

#define EXAMPLE_MODEL_PATH EXAMPLE_PATH "/resources/sim"


int test_index_setup(void** state)
{
    RuntimeModelDesc* m = calloc(1, sizeof(RuntimeModelDesc));
    *m = (RuntimeModelDesc){
        .runtime = {
             .runtime_model = "network_fmu",
             .sim_path = strdup(EXAMPLE_MODEL_PATH),
             .simulation_yaml = "data/simulation.yaml",
             .end_time = 3600,
             .log_level = 5,
             .virtual_model_name = FMIMODELC_VIRTUAL_MODEL_NAME,
         },
    };
    m->model.sim = calloc(1, sizeof(SimulationSpec));
    *state = m;
    return 0;
}


int test_index_teardown(void** state)
{
    RuntimeModelDesc* m = *state;
    if (m) {
        free(m->model.sim);
        free(m->runtime.sim_path);
        free(m);
    }
    return 0;
}


void test_index__scalar(void** state)
{
    RuntimeModelDesc* m = *state;
    FmuInstanceData   fmu = {
          .data = m,
    };
    fmu.variables.scalar.input = fmu_variable_index_make();
    fmu.variables.scalar.output = fmu_variable_index_make();
    m = model_runtime_create(m);

    /* Locate the Virtual Model scalar SV */
    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    assert_non_null(vm);
    assert_non_null(vm->model_desc->sv);
    SignalVector* sv = NULL;
    for (SignalVector* _ = vm->model_desc->sv; _ && _->name; _++) {
        if (strcmp(_->alias, "scalar_vector") == 0) {
            sv = _;
            break;
        }
    }
    assert_non_null(sv);
    assert_non_null(sv->name);
    ModelSignalIndex msi =
        signal_index(vm->model_desc, "scalar_vector", "counter");
    assert_non_null(msi.sv);
    assert_ptr_equal(msi.sv, sv);
    assert_string_equal(msi.sv->name, "scalar");
    assert_string_equal(msi.sv->alias, "scalar_vector");
    assert_string_equal(msi.sv->signal[msi.signal], "counter");

    /* Index the scalar signals. */
    fmimodelc_index_scalar_signals(&fmu);
    assert_int_equal(vector_len(&fmu.variables.scalar.input), 0);
    assert_int_equal(vector_len(&fmu.variables.scalar.output), 1);
    double* sig_counter = NULL;
    sig_counter = fmu_variable_find(&fmu.variables.scalar.output, 1);
    assert_non_null(sig_counter);
    assert_ptr_equal(sig_counter, &msi.sv->scalar[msi.signal]);

    /* Cleanup. */
    model_runtime_destroy(m);
    vector_reset(&fmu.variables.scalar.input);
    vector_reset(&fmu.variables.scalar.output);
}


void test_index__binary(void** state)
{
    RuntimeModelDesc* m = *state;
    FmuInstanceData   fmu = {
          .data = m,
    };
    fmu.variables.binary.rx = fmu_variable_index_make();
    fmu.variables.binary.tx = fmu_variable_index_make();
    m = model_runtime_create(m);

    /* Locate the Virtual Model scalar SV */
    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    assert_non_null(vm);
    assert_non_null(vm->model_desc->sv);
    SignalVector* sv = NULL;
    for (SignalVector* _ = vm->model_desc->sv; _ && _->name; _++) {
        if (strcmp(_->alias, "network_vector") == 0) {
            sv = _;
            break;
        }
    }
    assert_non_null(sv);
    assert_non_null(sv->name);
    ModelSignalIndex msi =
        signal_index(vm->model_desc, "network_vector", "can");
    assert_non_null(msi.sv);
    assert_ptr_equal(msi.sv, sv);
    assert_string_equal(msi.sv->name, "network");
    assert_string_equal(msi.sv->alias, "network_vector");
    assert_string_equal(msi.sv->signal[msi.signal], "can");

    /* Index the network signals. */
    fmimodelc_index_binary_signals(&fmu);
    assert_int_equal(vector_len(&fmu.variables.binary.rx), 4);
    assert_int_equal(vector_len(&fmu.variables.binary.tx), 4);

    /* Check the RX index. */
    uint32_t rx_vref[] = { 2, 4, 6, 8 };
    for (size_t i = 0; i < ARRAY_SIZE(rx_vref); i++) {
        // Each index should have a ModelSignalIndex with the same content.
        FmuSignalVectorIndex* var = NULL;
        var = fmu_variable_find(&fmu.variables.binary.rx, rx_vref[i]);
        assert_non_null(var);
        // TODO: Should this check happen, currently memory is only calloc'ed.
        // assert_memory_equal(var, &index, sizeof(SimbusVectorIndex));
    }

    /* Check the TX index. */
    uint32_t tx_vref[] = { 3, 5, 7, 9 };
    for (size_t i = 0; i < ARRAY_SIZE(tx_vref); i++) {
        // Each index should have a ModelSignalIndex with the same content.
        FmuSignalVectorIndex* var = NULL;
        var = fmu_variable_find(&fmu.variables.binary.tx, tx_vref[i]);
        assert_non_null(var);
        // TODO: Should this check happen, currently memory is only calloc'ed.
        // assert_memory_equal(var, &index, sizeof(SimbusVectorIndex));
    }

    /* Cleanup. */
    model_runtime_destroy(m);
    fmu_variable_index_destroy(&fmu.variables.binary.rx);
    fmu_variable_index_destroy(&fmu.variables.binary.tx);
}


int run_index_tests(void)
{
    void* s = test_index_setup;
    void* t = test_index_teardown;

    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_index__scalar, s, t),
        cmocka_unit_test_setup_teardown(test_index__binary, s, t),
    };

    return cmocka_run_group_tests_name("INDEX", tests, NULL, NULL);
}
