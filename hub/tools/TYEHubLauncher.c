#include <errno.h>
#include <copyfile.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail(const char *message) {
    fprintf(stderr, "TYE Hub: %s\n", message);
    (void)system("/usr/bin/osascript -e 'display alert \"TYE Hub cannot start\" message \"The local workspace or Hub build is unavailable. Check the TYE folder and staged Hub artifacts.\" as critical'");
    return 1;
}

static int path_join(char *output, size_t capacity,
                     const char *root, const char *suffix) {
    const int length = snprintf(output, capacity, "%s/%s", root, suffix);
    return length >= 0 && (size_t)length < capacity;
}

int main(int argc, char **argv) {
    char executable[PATH_MAX];
    uint32_t size = sizeof(executable);
    if (_NSGetExecutablePath(executable, &size) != 0) {
        return fail("The application path is too long.");
    }
    char resolved[PATH_MAX];
    if (realpath(executable, resolved) == NULL) {
        return fail("The application executable cannot be resolved.");
    }
    char *separator = strrchr(resolved, '/');
    if (separator == NULL) {
        return fail("The application path is invalid.");
    }
    *separator = '\0';

    char parent[PATH_MAX];
    char workspace[PATH_MAX];
    if (!path_join(parent, sizeof(parent), resolved, "../../..") ||
        realpath(parent, workspace) == NULL) {
        return fail("The workspace cannot be located.");
    }

    char host[PATH_MAX];
    char start_method[PATH_MAX];
    char runtime[PATH_MAX];
    char layout_directory[PATH_MAX];
    char layout[PATH_MAX];
    char layout_seed[PATH_MAX];
    if (!path_join(host, sizeof(host), workspace,
                   "hub/.build/bin/tye_host") ||
        !path_join(start_method, sizeof(start_method), workspace,
                   "hub/.build/bin/start_methods/tye_default_start_method.dylib") ||
        !path_join(runtime, sizeof(runtime), workspace,
                   "hub/.tye/runtime.json") ||
        !path_join(layout_directory, sizeof(layout_directory), workspace,
                   "hub/.tye/User") ||
        !path_join(layout, sizeof(layout), layout_directory,
                   "hub-layout-v4.ini") ||
        !path_join(layout_seed, sizeof(layout_seed), workspace,
                   "hub/.tye/Settings/HubLayout.ini") ||
        access(host, X_OK) != 0 || access(start_method, R_OK) != 0 ||
        access(runtime, R_OK) != 0) {
        return fail("A required local Hub artifact is missing.");
    }

    /* Forward one explicit project configuration instead of adding a second
       --runtime-config. The Host remains responsible for configuration validation. */
    int explicit_runtime = 0;
    int runtime_argument = 0;
    for (int index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--runtime-config") != 0) continue;
        if (explicit_runtime || index + 1 >= argc ||
            realpath(argv[index + 1], runtime) == NULL) {
            return fail("An explicit project runtime configuration is invalid.");
        }
        explicit_runtime = 1;
        runtime_argument = index + 1;
        ++index;
    }
    if (explicit_runtime) {
        char project_state[PATH_MAX];
        const int length = snprintf(project_state, sizeof(project_state), "%s", runtime);
        if (length < 0 || (size_t)length >= sizeof(project_state))
            return fail("The project runtime path is too long.");
        char *runtime_file = strrchr(project_state, '/');
        if (!runtime_file || strcmp(runtime_file + 1, "runtime.json") != 0)
            return fail("The project runtime must be .tye/runtime.json.");
        *runtime_file = '\0';
        char *state_directory = strrchr(project_state, '/');
        if (!state_directory || strcmp(state_directory + 1, ".tye") != 0 ||
            !path_join(layout_directory, sizeof(layout_directory), project_state, "User") ||
            !path_join(layout, sizeof(layout), layout_directory, "layout.ini"))
            return fail("The project state directory is invalid.");
    }

    if (mkdir(layout_directory, 0755) != 0 && errno != EEXIST) {
        return fail("The Editor layout directory cannot be created.");
    }
    if (!explicit_runtime &&
        copyfile(layout_seed, layout, NULL, COPYFILE_DATA | COPYFILE_EXCL) != 0 &&
        errno != EEXIST) {
        return fail("The Hub layout could not be initialized.");
    }
    if (setenv("TYE_EDITOR_LAYOUT_PATH", layout, 1) != 0 ||
        chdir(workspace) != 0) {
        return fail("The Hub workspace cannot be prepared.");
    }

    char **arguments = calloc((size_t)argc + 5, sizeof(char *));
    if (arguments == NULL) {
        return fail("The Host arguments cannot be allocated.");
    }
    arguments[0] = host;
    int next_argument = 1;
    if (!explicit_runtime) {
        arguments[next_argument++] = "--runtime-config";
        arguments[next_argument++] = runtime;
    }
    int explicit_epochs = 0;
    for (int index = 1; index < argc; ++index) {
        explicit_epochs |= strcmp(argv[index], "--epochs") == 0;
        arguments[next_argument++] = index == runtime_argument ? runtime : argv[index];
    }
    if (!explicit_epochs) {
        arguments[next_argument++] = "--epochs";
        arguments[next_argument++] = "1000000000";
    }
    execv(host, arguments);
    free(arguments);
    return fail("The Host could not be launched.");
}
