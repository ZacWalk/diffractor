@{
    schema = 1
    project = @{
        name = 'diffractor'
        type = 'gui'
        'default-target' = 'diffractor'
    }
    # Diffractor's CMake fetches its own pins - the archives in cmake/dd-dependencies.json and the sibling
    # libraries' commits in cmake/Diffractor*.cmake - and dd's dependency names cannot spell 7-Zip's two
    # entries there, 7zr and 7zip-extra, which begin with a digit.
    dependencies = @{ owner = 'application' }
    build = @{
        # Debug's suite runs for longer than the ten minutes dd gives a CTest run, so dd tests Debug with
        # every check but that one; ctest --preset debug runs them all.
        'x64-windows' = @{
            debug = @{ configure = 'debug'; build = 'debug'; test = 'debug-checks' }
            release = 'release'
        }
        'x64-linux' = @{
            debug = 'linux-debug'
            release = 'linux-release'
        }
    }
    requirements = @{
        tools = @{
            python = @{ minimum = '3.9.0' }
        }
    }
    targets = @(
        @{
            id = 'diffractor'
            kind = 'gui'
            'cmake-target' = 'diffractor'
            'test-label' = 'diffractor'
            'debug-path' = 'exe/diffractor64-d.exe'
            'release-path' = 'exe/diffractor64.exe'
            platforms = @('x64-windows')
        }
    )
    # Diffractor's own commands, each run by tools/dd-project.ps1 through tools/diffractor.ps1.
    commands = @{
        desktop = @{
            description = 'Bump the build number, build Release x86 and x64, test, sign and package diffractor-setup.exe and diffractor.zip'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 9999
            platforms = @('x64-windows')
            parameters = @{
                'no-bump' = @{ type = 'boolean'; default = $false; description = 'Package the build number already in the tree' }
            }
        }
        store = @{
            description = 'Bump the build number, build the Store binary, test, sign and package its MSIX and Partner Center upload'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 9999
            platforms = @('x64-windows')
            parameters = @{
                'no-bump' = @{ type = 'boolean'; default = $false; description = 'Package the build number already in the tree' }
            }
        }
        deploy = @{
            description = 'Upload diffractor-setup.exe and diffractor.zip to Google Cloud Storage'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 1800
            platforms = @('x64-windows')
        }
        release = @{
            description = 'Tag HEAD and publish a GitHub release with diffractor-setup.exe and diffractor.zip'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 1800
            platforms = @('x64-windows')
        }
        run32 = @{
            description = 'Build Release x86 when src/ is newer than it, and start diffractor32.exe'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 3600
            platforms = @('x64-windows')
        }
        cpu = @{
            description = 'Build Release x64 when src/ is newer than it, and start it on the software renderer'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 3600
            platforms = @('x64-windows')
        }
        bean = @{
            description = 'Run the release gate with the tests'' temporary files on the bean NAS (\\bean.local\home\tmp)'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 3600
            platforms = @('x64-windows')
        }
        code = @{
            description = 'Open VS Code on the repository in a Visual Studio developer environment'
            script = 'tools/dd-project.ps1'
            effects = 'read'
            'timeout-secs' = 300
            platforms = @('x64-windows')
        }
        vs = @{
            description = 'Build Debug x64 and open it in the Visual Studio debugger, where F5 starts it'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'supports-dry-run' = $true
            'timeout-secs' = 3600
            platforms = @('x64-windows')
            parameters = @{
                config = @{ type = 'string'; choices = @('Debug', 'Release'); default = 'Debug'; description = 'The configuration to build and debug' }
                'no-build' = @{ type = 'boolean'; default = $false; description = 'Debug the binary already in exe/' }
                open = @{ type = 'string'; default = ''; description = 'A file or folder for Diffractor to open; none by default' }
            }
        }
        loc = @{
            description = 'Regenerate the location files in exe/ from GeoNames'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 3600
            platforms = @('x64-windows')
        }
        'bump-build' = @{
            description = 'Increment the build number in every version file'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 60
            platforms = @('x64-windows')
        }
        'bump-ver' = @{
            description = 'Increment the patch version and the build number in every version file'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 60
            platforms = @('x64-windows')
        }
        'clear-cache' = @{
            description = 'Clear the Windows icon and thumbnail caches, restarting Explorer'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 120
            platforms = @('x64-windows')
        }
        setup = @{
            description = 'Install the packages the Linux build needs, with sudo; on Windows, report the tooling'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 3600
            parameters = @{
                check = @{ type = 'boolean'; default = $false; description = 'Report the missing packages and install nothing' }
            }
        }
        info = @{
            description = 'Report the host, the tools/dd.py build directory and binary, and the tooling found'
            script = 'tools/dd-project.ps1'
            effects = 'read'
            'timeout-secs' = 120
            parameters = @{
                config = @{ type = 'string'; choices = @('Debug', 'Release'); default = 'Debug'; description = 'The configuration to report on' }
                arch = @{ type = 'string'; choices = @('x64', 'x86', 'arm64'); default = 'x64'; description = 'The Windows architecture to report on' }
            }
        }
        linux = @{
            description = 'Build the Linux application and run it until it exits - from Windows in WSL, shown through WSLg'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 9999
            parameters = @{
                config = @{ type = 'string'; choices = @('Debug', 'Release'); default = 'Release'; description = 'The configuration to build and run' }
                open = @{ type = 'string'; default = ''; description = 'A file or folder for Diffractor to open; none by default' }
            }
        }
        deb = @{
            description = 'Build the Linux Release and package it as a .deb in the repository root - from Windows in WSL'
            script = 'tools/dd-project.ps1'
            effects = 'write'
            'timeout-secs' = 9999
        }
    }
}
