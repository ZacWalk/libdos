@{
    schema = 1
    project = @{
        name = 'libdos'
        type = 'gui'
        'default-target' = 'app'
    }
    dependencies = @{ owner = 'dd' }
    build = @{
        'x64-windows' = @{
            debug = 'debug'
            release = 'release'
        }
        'x64-linux' = @{
            debug = 'linux-debug'
            release = 'linux-release'
        }
    }
    targets = @(
        @{
            id = 'app'
            kind = 'gui'
            'cmake-target' = 'dui'
            'test-label' = 'libdos'
            'debug-path' = 'exe/dui-d{exe}'
            'release-path' = 'exe/dui{exe}'
            platforms = @('x64-windows')
        },
        @{
            id = 'cli'
            kind = 'cli'
            'cmake-target' = 'demu'
            'test-label' = 'libdos'
            'debug-path' = 'exe/demu-d{exe}'
            'release-path' = 'exe/demu{exe}'
            platforms = @('x64-windows', 'x64-linux')
        },
        @{
            id = 'dimg'
            kind = 'cli'
            'cmake-target' = 'dimg'
            'test-label' = 'libdos'
            'debug-path' = 'exe/dimg-d{exe}'
            'release-path' = 'exe/dimg{exe}'
            platforms = @('x64-windows', 'x64-linux')
        }
    )
    commands = @{
        bench = @{
            description = "Compile a C source for DOS with ddc and run it in demu, reporting its size and the work it does. Defaults to dos/bench/bench.c."
            script = 'cmake/project-command.ps1'
            effects = 'read'
            'supports-dry-run' = $true
            'timeout-secs' = 1800
            parameters = @{
                source = @{ type = 'string'; default = 'dos/bench/bench.c'; description = 'C source inside the project.' }
                cpu = @{ type = 'string'; default = '8086'; choices = @('8086', '386'); description = 'The processor to compile for.' }
                config = @{ type = 'string'; default = 'release'; choices = @('debug', 'release') }
            }
        }
    }
}
