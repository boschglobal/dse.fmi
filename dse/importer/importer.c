// Copyright 2024 Robert Bosch GmbH
//
// SPDX-License-Identifier: Apache-2.0

#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <unistd.h>
#include <getopt.h>
#include <limits.h>
#include <fmi2FunctionTypes.h>
#include <fmi3FunctionTypes.h>
#include <dse/importer/importer.h>
#include <dse/fmu/fmu.h>
#include <dse/logger.h>


uint8_t __log_level__ = LOG_ERROR; /* LOG_ERROR LOG_INFO LOG_DEBUG LOG_TRACE */
uint8_t __verbose__ = 0;


/**
Importer for FMU with Model Runtime
====================================

This Importer is able to load and operate an FMU with a simple Co-Simulation.

Support for both FMI 2 and FMI 3 Co-Simulation.

*/


/* Define types for the FMI 2 inteface methods being used. */
typedef void* (*fmi2Instantiate)();
typedef int32_t (*fmi2SetDebugLogging)();
typedef int32_t (*fmi2EnterInitializationMode)();
typedef int32_t (*fmi2ExitInitializationMode)();
typedef int32_t (*fmi2GetReal)();
typedef int32_t (*fmi2GetString)();
typedef int32_t (*fmi2SetReal)();
typedef int32_t (*fmi2SetString)();
typedef int32_t (*fmi2DoStep)();
typedef void (*fmi2FreeInstance)();


/* Define types for the FMI 3 inteface methods being used. */
typedef void* (*fmi3InstantiateCoSimulation)();
typedef int32_t (*fmi3EnterInitializationMode)();
typedef int32_t (*fmi3ExitInitializationMode)();
typedef int32_t (*fmi3GetFloat64)();
typedef int32_t (*fmi3GetBinary)();
typedef int32_t (*fmi3SetFloat64)();
typedef int32_t (*fmi3SetBinary)();
typedef int32_t (*fmi3SetString)();
typedef int32_t (*fmi3DoStep)();
typedef void (*fmi3FreeInstance)();


#define UNUSED(x)      ((void)x)
#define ARRAY_SIZE(x)  (sizeof(x) / sizeof(x[0]))
#define MODEL_XML_FILE "modelDescription.xml"


#define OPT_LIST       "hs:X:P:Bvc:I:S:"
static struct option long_options[] = {
    { "help", no_argument, NULL, 'h' },
    { "step_size", optional_argument, NULL, 's' },
    { "steps", optional_argument, NULL, 'X' },
    { "platform", optional_argument, NULL, 'P' },
    { "push_pull", no_argument, NULL, 'B' },
    { "verbose", no_argument, NULL, 'v' },
    { "csv", required_argument, NULL, 'c' },
    { "init", required_argument, NULL, 'I' },
    { "init_string", required_argument, NULL, 'S' },
    { 0, 0, 0, 0 },
};

static inline void print_usage()
{
    printf("usage: fmuImporter [options] [<fmu_path>]\n\n");
    printf("      [<fmu_path>] (defaults to working directory)\n");
    printf("      [-h, --help]\n");
    printf("      [-s, --step_size]\n");
    printf("      [-X, --steps]\n");
    printf("      [-P, --platform] (defaults to linux-amd64)\n");
    printf("      [-B, --push_pull]\n");
    printf("      [-v, --verbose]\n");
    printf("      [-c, --csv=<csv_file>]\n");
    printf("      [-I, --init=<vr=value,...>] (Real, set before init)\n");
    printf("      [-S, --init_string=<vr=value,...>] (String, set before "
           "init)\n");
}

void _log(const char* format, ...)
{
    printf("Importer: ");
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

static void _apply_samples(CsvDesc* c, double simulation_time)
{
    if (c == NULL) return;

    /* Apply value sets from CSV. */
    while ((c->timestamp >= 0) && (c->timestamp <= simulation_time)) {
        size_t idx = 0;
        char*  _saveptr = NULL;
        char*  _valueptr;
        strtok_r(c->line, CSV_DELIMITER, &_saveptr);  // Consume the timestamp.
        while ((_valueptr = strtok_r(NULL, CSV_DELIMITER, &_saveptr))) {
            errno = 0;
            double v = strtod(_valueptr, NULL);
            if (errno == 0) {
                double* signal = NULL;
                vector_at(&c->index, idx, &signal);
                if (signal) *signal = v;
            } else {
                _log("Error decoding sample [%f][%zu]", c->timestamp, idx);
            }
            /* Check limit. */
            if (++idx >= vector_len(&c->index)) break;
        }
        /* Load the next line. */
        if (csv_read_line(c) == false) break;
    }
}

static void _fmu2_log(fmi2ComponentEnvironment componentEnvironment,
    fmi2String instanceName, fmi2Status status, fmi2String category,
    fmi2String message, ...)
{
    UNUSED(componentEnvironment);
    UNUSED(instanceName);

    static const char* statusString[] = { "OK", "Warning", "Discard", "Error",
        "Fatal", "Pending" };
    switch (status) {
    case 0:
    case 1:
    case 2:
    case 5:
        if (__verbose__) {
            printf(
                "Fmu: [%s:%s] %s\n", category, statusString[status], message);
            fflush(stdout);
        }
        break;
    default:
        printf("Fmu: [%s:%s] %s\n", category, statusString[status], message);
        fflush(stdout);
    }
}

static int _run_fmu2_cosim(modelDescription* desc, void* handle,
    double step_size, unsigned int steps, CsvDesc* csv, InitList* init_real,
    InitList* init_string)
{
    /* Setup the FMU
     * ============= */
    fmi2Component* fmu = NULL;

    /* fmi2Instantiate */
    char* dlerror_str;
    dlerror();
    fmi2Instantiate instantiate = dlsym(handle, "fmi2Instantiate");
    dlerror_str = dlerror();
    if (dlerror_str || instantiate == NULL) {
        _log("ERROR: could not load fmi2Instantiate() from FMU: %s",
            dlerror_str);
        return EINVAL;
    }
    if (instantiate == NULL) {
        return EINVAL;
    }
    fmi2CallbackFunctions functions = {
        .logger = _fmu2_log,
    };
    fmu = instantiate(
        "fmu", fmi2CoSimulation, "guid", "resources", &functions, true, true);
    if (fmu == NULL) return EINVAL;

    /* fmi2SetDebugLogging */
    fmi2SetDebugLogging set_debug_logging =
        dlsym(handle, "fmi2SetDebugLogging");
    if (set_debug_logging == NULL) return EINVAL;
    const char* log_categories[] = { "All" };
    set_debug_logging(fmu, fmi2True, 1, log_categories);

    /* Load Get and Set functions. */
    fmi2GetReal get_real = dlsym(handle, "fmi2GetReal");
    if (get_real == NULL) return EINVAL;
    fmi2GetString get_string = dlsym(handle, "fmi2GetString");
    if (get_string == NULL) return EINVAL;
    fmi2SetReal set_real = dlsym(handle, "fmi2SetReal");
    if (set_real == NULL) return EINVAL;
    fmi2SetString set_string = dlsym(handle, "fmi2SetString");
    if (set_string == NULL) return EINVAL;

    /* Initial values (Instantiated state). */
    if (init_real->count) {
        double* val = init_real_values(init_real, desc);
        set_real(fmu, init_real->vr, init_real->count, val);
        free(val);
    }
    if (init_string->count) {
        set_string(fmu, init_string->vr, init_string->count, init_string->val);
    }

    /* fmi2EnterInitializationMode */
    fmi2EnterInitializationMode enter_init_mode =
        dlsym(handle, "fmi2EnterInitializationMode");
    if (enter_init_mode == NULL) return EINVAL;
    enter_init_mode(fmu);

    /* fmi2ExitInitializationMode */
    fmi2ExitInitializationMode exit_init_mode =
        dlsym(handle, "fmi2ExitInitializationMode");
    if (exit_init_mode == NULL) return EINVAL;
    exit_init_mode(fmu);

    if (__verbose__) {
        unsigned int* vr;
        double*       val;
        size_t        count = init_readback_alloc(desc, init_real, &vr, &val);
        get_real(fmu, vr, count, val);
        init_readback_log(vr, val, count);
    }


    /* Step the FMU
     * ============ */
    double model_time = 0.0;
    _log("Scalar Variables: Input %lu, Output %lu", desc->real.rx_count,
        desc->real.tx_count);
    _log("Binary Variables: Input %lu, Output %lu", desc->binary.rx_count,
        desc->binary.tx_count);

    _apply_samples(csv, model_time);

    /* fmi2DoStep */
    fmi2DoStep do_step = dlsym(handle, "fmi2DoStep");
    if (do_step == NULL) return EINVAL;

    for (size_t step = 0; step < steps; step++) {
        for (size_t i = 0; i < desc->binary.rx_count; i++) {
            if (desc->binary.rx_binary_info == NULL) continue;
            if (desc->binary.rx_binary_info[i]->mime_type == NULL) continue;

            char msg[128];
            snprintf(msg, sizeof(msg), "Importer to FMU RX:%zu (step=%zu)", i,
                step + 1);
            network_push(desc->binary.rx_binary_info[i]->mime_type,
                (uint8_t**)&desc->binary.val_rx_binary[i],
                &desc->binary.val_size_rx_binary[i], 1000 + i, msg, true);
        }

        set_string(fmu, desc->binary.vr_rx_binary, desc->binary.rx_count,
            desc->binary.val_rx_binary);
        for (size_t i = 0; i < desc->binary.rx_count; i++) {
            /* Release the string (FMU should have duplicated). */
            if (desc->binary.val_rx_binary[i]) {
                free(desc->binary.val_rx_binary[i]);
                desc->binary.val_rx_binary[i] = NULL;
                desc->binary.val_size_rx_binary[i] = 0;
            }
        }
        set_real(fmu, desc->real.vr_rx_real, desc->real.rx_count,
            desc->real.val_rx_real);

        if (__verbose__) {
            _log("Calling fmi2DoStep(): model_time=%f, step_size=%f",
                model_time, step_size);
        }
        int rc = do_step(fmu, model_time, step_size);
        if (rc != 0) {
            _log("step() returned error code: %d", rc);
        }

        /* Read from FMU. */
        get_real(fmu, desc->real.vr_tx_real, desc->real.tx_count,
            desc->real.val_tx_real);
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            /* Release the current string. */
            if (desc->binary.val_tx_binary[i]) {
                free(desc->binary.val_tx_binary[i]);
                desc->binary.val_tx_binary[i] = NULL;
                desc->binary.val_size_tx_binary[i] = 0;
            }
        }
        get_string(fmu, desc->binary.vr_tx_binary, desc->binary.tx_count,
            desc->binary.val_tx_binary);
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            /* Duplicate received strings (in-case FMU releases). */
            if (desc->binary.val_tx_binary[i]) {
                desc->binary.val_tx_binary[i] =
                    strdup(desc->binary.val_tx_binary[i]);
                desc->binary.val_size_tx_binary[i] =
                    strlen(desc->binary.val_tx_binary[i]) + 1;
            } else {
                desc->binary.val_size_tx_binary[i] = 0;
            }
        }

        /* From FMU perspective: (TX ->) Bus -> Rx. */
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            if (desc->binary.tx_binary_info == NULL) continue;
            if (desc->binary.tx_binary_info[i]->mime_type == NULL) continue;
            char buffer[1024];
            network_pull(desc->binary.tx_binary_info[i]->mime_type,
                (uint8_t*)desc->binary.val_tx_binary[i],
                desc->binary.val_size_tx_binary[i], buffer, sizeof(buffer),
                true);
            char* p = buffer;
            while (strlen(p)) {
                char* msg = NULL;
                asprintf(&msg, "FMU TX:%zu to Importer: %s", i, p);
                _log("%s", msg);
                free(msg);

                p = p + strlen(p) + 1;
                if (p >= buffer + sizeof(buffer)) break;
            }
        }

        /* Increment model time. */
        model_time += step_size;

        _apply_samples(csv, model_time);
    }

    if (desc->real.tx_count <= 50 || __verbose__) {
        _log("Scalar Variables (RX):");
        for (size_t i = 0; i < desc->real.rx_count; i++) {
            _log("  [%d] %lf", desc->real.vr_rx_real[i],
                desc->real.val_rx_real[i]);
        }
        _log("Scalar Variables (TX):");
        for (size_t i = 0; i < desc->real.tx_count; i++) {
            _log("  [%d] %lf", desc->real.vr_tx_real[i],
                desc->real.val_tx_real[i]);
        }
        if (__verbose__) {
            _log("String Variables:");
            for (size_t i = 0; i < desc->binary.tx_count; i++) {
                _log("  [%d] %s", desc->binary.vr_tx_binary[i],
                    desc->binary.val_tx_binary[i]);
            }
        }
    }


    /* Terminate/Free the FMU
     * ====================== */
    fmi2FreeInstance free_instance = dlsym(handle, "fmi2FreeInstance");
    if (free_instance == NULL) return EINVAL;
    free_instance(fmu);

    return 0;
}


static void _fmu3_log(fmi3InstanceEnvironment instanceEnvironment,
    fmi3Status status, fmi3String category, fmi3String message)
{
    UNUSED(instanceEnvironment);

    static const char* statusString[] = { "OK", "Warning", "Discard", "Error",
        "Fatal" };
    switch (status) {
    case 0:
    case 1:
    case 2:
        if (__verbose__) {
            printf(
                "Fmu: [%s:%s] %s\n", category, statusString[status], message);
            fflush(stdout);
        }
        break;
    default:
        printf("Fmu: [%s:%s] %s\n", category, statusString[status], message);
        fflush(stdout);
    }
}

static int _run_fmu3_cosim(modelDescription* desc, void* handle,
    double step_size, unsigned int steps, CsvDesc* csv, InitList* init_real,
    InitList* init_string)
{
    /* Setup the FMU
     * ============= */
    void* fmu = NULL;

    /* fmi3Instantiate */
    fmi3InstantiateCoSimulation instantiate =
        dlsym(handle, "fmi3InstantiateCoSimulation");
    if (instantiate == NULL) return EINVAL;
    fmu = instantiate("fmu", "guid", "resources", false, true, false, false,
        NULL, 0, NULL, &_fmu3_log, NULL);
    if (fmu == NULL) return EINVAL;

    /* Load Get and Set functions. */
    fmi3GetFloat64 get_float64 = dlsym(handle, "fmi3GetFloat64");
    if (get_float64 == NULL) return EINVAL;
    fmi3GetBinary get_binary = dlsym(handle, "fmi3GetBinary");
    if (get_binary == NULL) return EINVAL;
    fmi3SetFloat64 set_float64 = dlsym(handle, "fmi3SetFloat64");
    if (set_float64 == NULL) return EINVAL;
    fmi3SetBinary set_binary = dlsym(handle, "fmi3SetBinary");
    if (set_binary == NULL) return EINVAL;

    /* Initial values (Instantiated state). */
    if (init_real->count) {
        double* val = init_real_values(init_real, desc);
        set_float64(
            fmu, init_real->vr, init_real->count, val, init_real->count);
        free(val);
    }
    if (init_string->count) {
        fmi3SetString set_string = dlsym(handle, "fmi3SetString");
        if (set_string == NULL) return EINVAL;
        set_string(fmu, init_string->vr, init_string->count, init_string->val,
            init_string->count);
    }

    /* fmi3EnterInitializationMode */
    fmi3EnterInitializationMode enter_init_mode =
        dlsym(handle, "fmi3EnterInitializationMode");
    if (enter_init_mode == NULL) return EINVAL;
    enter_init_mode(fmu, 0, 0, 0, 0, 0);

    /* fmi3ExitInitializationMode */
    fmi3ExitInitializationMode exit_init_mode =
        dlsym(handle, "fmi3ExitInitializationMode");
    if (exit_init_mode == NULL) return EINVAL;
    exit_init_mode(fmu);

    if (__verbose__) {
        unsigned int* vr;
        double*       val;
        size_t        count = init_readback_alloc(desc, init_real, &vr, &val);
        get_float64(fmu, vr, count, val, count);
        init_readback_log(vr, val, count);
    }


    /* Step the FMU
     * ============ */
    double model_time = 0.0;
    _log("Scalar Variables: Input %lu, Output %lu", desc->real.rx_count,
        desc->real.tx_count);
    _log("Binary Variables: Input %lu, Output %lu", desc->binary.rx_count,
        desc->binary.tx_count);

    _apply_samples(csv, model_time);

    /* fmi3DoStep */
    fmi3DoStep do_step = dlsym(handle, "fmi3DoStep");
    if (do_step == NULL) return EINVAL;
    fmi3FreeInstance free_instance = dlsym(handle, "fmi3FreeInstance");
    if (free_instance == NULL) return EINVAL;

    for (size_t step = 0; step < steps; step++) {
        for (size_t i = 0; i < desc->binary.rx_count; i++) {
            if (desc->binary.rx_binary_info == NULL) continue;
            if (desc->binary.rx_binary_info[i] == NULL) continue;
            if (desc->binary.rx_binary_info[i]->mime_type == NULL) continue;

            char msg[128];
            snprintf(msg, sizeof(msg), "Importer to FMU RX:%zu (step=%zu)", i,
                step + 1);
            network_push(desc->binary.rx_binary_info[i]->mime_type,
                (uint8_t**)&desc->binary.val_rx_binary[i],
                &desc->binary.val_size_rx_binary[i], 1000 + i, msg, true);
        }

        set_binary(fmu, desc->binary.vr_rx_binary, desc->binary.rx_count,
            desc->binary.val_size_rx_binary, desc->binary.val_rx_binary,
            desc->binary.rx_count);
        for (size_t i = 0; i < desc->binary.rx_count; i++) {
            /* Release the string (FMU should have duplicated). */
            if (desc->binary.val_rx_binary[i]) {
                free(desc->binary.val_rx_binary[i]);
                desc->binary.val_rx_binary[i] = NULL;
                desc->binary.val_size_rx_binary[i] = 0;
            }
        }
        set_float64(fmu, desc->real.vr_rx_real, desc->real.rx_count,
            desc->real.val_rx_real, desc->real.rx_count);

        if (__verbose__) {
            _log("Calling fmi3DoStep(): model_time=%f, step_size=%f",
                model_time, step_size);
        }
        fmi3Boolean event_handling_needed = false;
        fmi3Boolean terminate_simulation = false;
        fmi3Boolean early_return = false;
        fmi3Float64 last_successful_time = model_time;
        int         rc =
            do_step(fmu, model_time, step_size, true, &event_handling_needed,
                &terminate_simulation, &early_return, &last_successful_time);
        if (rc != 0) {
            _log("step() returned error code: %d", rc);
        }

        /* Read from FMU. */
        get_float64(fmu, desc->real.vr_tx_real, desc->real.tx_count,
            desc->real.val_tx_real, desc->real.tx_count);
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            free(desc->binary.val_tx_binary[i]);
            desc->binary.val_tx_binary[i] = NULL;
            desc->binary.val_size_tx_binary[i] = 0;
        }
        get_binary(fmu, desc->binary.vr_tx_binary, desc->binary.tx_count,
            desc->binary.val_size_tx_binary, desc->binary.val_tx_binary,
            desc->binary.tx_count);
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            if (desc->binary.val_tx_binary[i]) {
                desc->binary.val_tx_binary[i] =
                    strdup(desc->binary.val_tx_binary[i]);
                if (desc->binary.val_tx_binary[i] == NULL) {
                    _log("ERROR: could not copy FMU binary output");
                    for (size_t j = i + 1; j < desc->binary.tx_count; j++) {
                        desc->binary.val_tx_binary[j] = NULL;
                        desc->binary.val_size_tx_binary[j] = 0;
                    }
                    free_instance(fmu);
                    return ENOMEM;
                }
                desc->binary.val_size_tx_binary[i] =
                    strlen(desc->binary.val_tx_binary[i]) + 1;
            } else {
                desc->binary.val_size_tx_binary[i] = 0;
            }
        }

        /* From FMU perspective: (TX ->) Bus -> Rx. */
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            if (desc->binary.tx_binary_info == NULL) continue;
            if (desc->binary.tx_binary_info[i] == NULL) continue;
            if (desc->binary.tx_binary_info[i]->mime_type == NULL) continue;
            char buffer[1024];
            network_pull(desc->binary.tx_binary_info[i]->mime_type,
                (uint8_t*)desc->binary.val_tx_binary[i],
                desc->binary.val_size_tx_binary[i], buffer, sizeof(buffer),
                true);
            char* p = buffer;
            while (strlen(p)) {
                _log("FMU TX:%zu to Importer: %s", i, p);
                p = p + strlen(p) + 1;
                if (p >= buffer + sizeof(buffer)) break;
            }
        }

        /* Increment model time. */
        model_time =
            early_return ? last_successful_time : model_time + step_size;

        _apply_samples(csv, model_time);
        if (terminate_simulation) break;
    }

    if (desc->real.tx_count <= 50 || __verbose__) {
        _log("Scalar Variables (RX):");
        for (size_t i = 0; i < desc->real.rx_count; i++) {
            _log("  [%d] %lf", desc->real.vr_rx_real[i],
                desc->real.val_rx_real[i]);
        }
        _log("Scalar Variables (TX):");
        for (size_t i = 0; i < desc->real.tx_count; i++) {
            _log("  [%d] %lf", desc->real.vr_tx_real[i],
                desc->real.val_tx_real[i]);
        }
        _log("String Variables:");
        for (size_t i = 0; i < desc->binary.tx_count; i++) {
            _log("  [%d] %s", desc->binary.vr_tx_binary[i],
                desc->binary.val_tx_binary[i]);
        }
    }


    /* Terminate/Free the FMU
     * ====================== */
    free_instance(fmu);

    return 0;
}


static inline void _parse_arguments(int argc, char** argv, double* step_size,
    unsigned int* steps, const char** fmu_path, const char** platform,
    bool* push_pull, const char** csv_path, InitList* init_real,
    InitList* init_string)
{
    extern int   optind, optopt;
    extern char* optarg;
    int          c;
    /* Parse the named options. */
    optind = 1;
    while ((c = getopt_long(argc, argv, OPT_LIST, long_options, NULL)) != -1) {
        switch (c) {
        case 'h': {
            print_usage();
            exit(0);
        }
        default:
            break;
        }
    }

    optind = 1;
    while ((c = getopt_long(argc, argv, OPT_LIST, long_options, NULL)) != -1) {
        switch (c) {
        case 'h':
            break;
        case 's':
            if (optarg) *step_size = atof(optarg);
            break;
        case 'X':
            if (optarg) *steps = atoi(optarg);
            break;
        case 'P':
            *platform = optarg;
            break;
        case 'B':
            *push_pull = 1;
            break;
        case 'v':
            __verbose__ = 1;
            break;
        case 'c':
            *csv_path = optarg;
            break;
        case 'I':
            init_list_parse(init_real, optarg);
            break;
        case 'S':
            init_list_parse(init_string, optarg);
            break;
        default:
            exit(1);
        }
    }

    // get the fmu Path
    if ((optind + 1) <= argc) {
        *fmu_path = argv[optind];
    }
}

bool push_pull_enabled;

int main(int argc, char** argv)
{
    double       step_size = 0.0005;
    unsigned int steps = 10;
    const char*  fmu_path = NULL;
    const char*  platform = "linux-amd64";
    const char*  csv_path = NULL;
    InitList     init_real = { 0 };
    InitList     init_string = { 0 };

    static char _cwd[PATH_MAX];


    /* Parse arguments
     * =============== */
    _parse_arguments(argc, argv, &step_size, &steps, &fmu_path, &platform,
        &push_pull_enabled, &csv_path, &init_real, &init_string);
    getcwd(_cwd, PATH_MAX);
    if (fmu_path == NULL) {
        fmu_path = _cwd;
    }
    errno = 0;
    if (chdir(fmu_path)) {
        _log("ERROR: Could not change to FMU path: %s", fmu_path);
        return errno || EINVAL;
    }
    getcwd(_cwd, PATH_MAX);
    _log("FMU Dir: %s", _cwd);
    _log("Step Size: %f", step_size);
    _log("Steps: %u", steps);
    _log("CSV Input: %s", csv_path);
    _log("Platform: %s", platform);
    _log("Loading FMU Definition: %s", MODEL_XML_FILE);
    modelDescription* desc = parse_model_desc(MODEL_XML_FILE, platform);
    if (desc == NULL) {
        _log("ERROR: Could not parse the model correctly!");
        return EINVAL;
    }
    _log("FMU Version: %d", atoi(desc->version));

    /* Load the FMU
     * ============ */
    _log("Loading FMU: %s", desc->fmu_lib_path);
    dlerror();
    void* handle = dlopen(desc->fmu_lib_path, RTLD_NOW | RTLD_LOCAL);
    if (handle == NULL) {
        _log("ERROR: dlopen call failed: %s", dlerror());
        _log("Model library not loaded!");
        return ENOSYS;
    }

    /* Load CSV Samples
     * ================ */
    _log("Loading CSV: %s", csv_path);
    CsvDesc* csv = csv_open(csv_path);
    csv_index(csv, desc->real.vr_rx_real, desc->real.val_rx_real,
        desc->real.rx_count);

    /* Run a CoSimulation
     * ================== */
    int rc = 0;
    switch (atoi(desc->version)) {
    case 2:
        rc = _run_fmu2_cosim(
            desc, handle, step_size, steps, csv, &init_real, &init_string);
        break;
    case 3:
        rc = _run_fmu3_cosim(
            desc, handle, step_size, steps, csv, &init_real, &init_string);
        break;
    default:
        _log("Unsupported FMI version (%s)!", desc->version);
        return EINVAL;
    }
    _log("Simulation return value: %d", rc);

    /* Release allocated resources
     * =========================== */
    free(desc->version);
    free(desc->fmu_lib_path);
    for (size_t i = 0; i < desc->binary.tx_count; i++) {
        if (desc->binary.val_tx_binary[i]) {
            free(desc->binary.val_tx_binary[i]);
            desc->binary.val_tx_binary[i] = NULL;
        }
        if (desc->binary.tx_binary_info[i]) {
            free(desc->binary.tx_binary_info[i]->mime_type);
            free(desc->binary.tx_binary_info[i]->start);
            free(desc->binary.tx_binary_info[i]->type);
            free(desc->binary.tx_binary_info[i]);
        }
    }
    for (size_t i = 0; i < desc->binary.rx_count; i++) {
        if (desc->binary.val_rx_binary[i]) {
            free(desc->binary.val_rx_binary[i]);
            desc->binary.val_rx_binary[i] = NULL;
        }
        if (desc->binary.rx_binary_info[i]) {
            free(desc->binary.rx_binary_info[i]->mime_type);
            free(desc->binary.rx_binary_info[i]->start);
            free(desc->binary.rx_binary_info[i]->type);
            free(desc->binary.rx_binary_info[i]);
        }
    }
    free(desc->binary.rx_binary_info);
    free(desc->binary.tx_binary_info);

    free(desc->binary.vr_tx_binary);
    free(desc->binary.val_tx_binary);
    free(desc->binary.val_size_tx_binary);
    free(desc->binary.vr_rx_binary);
    free(desc->binary.val_rx_binary);
    free(desc->binary.val_size_rx_binary);
    free(desc->real.vr_tx_real);
    free(desc->real.val_tx_real);
    free(desc->real.vr_rx_real);
    free(desc->real.val_rx_real);
    free(desc);

    dlclose(handle);
    csv_close(csv);
    init_list_free(&init_real);
    init_list_free(&init_string);

    /* Return result. */
    return rc;
}
