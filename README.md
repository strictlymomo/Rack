# VCV Rack

_Rack_ is the host application for the VCV virtual Eurorack modular synthesizer platform.

- [VCV website](https://vcvrack.com/)
- [Manual](https://vcvrack.com/manual/)
- [Support](https://vcvrack.com/support)
- [Module Library](https://library.vcvrack.com/)
- [Rack source code](https://github.com/VCVRack/Rack)
- [Building](https://vcvrack.com/manual/Building)
- [Communities](https://vcvrack.com/manual/Communities)
- [Licenses](LICENSE.md) ([HTML](LICENSE.html))

## Local development

`make dep` builds the dependency libraries.
The `dep` target downloads sources with `wget`.
A GitHub download can fail when `wget` returns HTTP 618.
`/tmp/rack-wget.sh` is a local curl script.

If `wget` fails with HTTP 618, run `make dep WGET=/tmp/rack-wget.sh`.

`make` builds the Rack library and the `Rack` binary.

`make run` starts development mode (`./Rack -d`).

`make run` builds Rack when the binary is absent or old.

`RACK_USER_DIR` sets the user data path.
On macOS, the path is `~/Library/Application Support/Rack2-dev`.
On Linux, the path is `~/.local/share/Rack2-dev`.
On Windows, the path is `%LOCALAPPDATA%/Rack2-dev`.
The directory stores patches, settings, and plugins.

`make run` does not delete that directory.
`make run` creates the `patches` directory when the directory is absent.
If `settings.json` is absent and the repository file exists, `make run` copies it.
If the Fundamental plugin is absent and the repository copy exists, `make run` copies it.

On macOS, `make run` links `/tmp/Rack2` to this repository.

`make dev` runs `scripts/dev-restart.sh`.
This script is the development supervisor.
The supervisor uses the macOS user path.

The supervisor checks each plugin directory under `plugins`.
The directory must contain a Makefile.
The supervisor builds that plugin when a source file or `plugin.json` is newer than the installed `plugin.dylib`.
The supervisor waits for three seconds after the last source change.

The supervisor copies the unpacked plugin to `~/Library/Application Support/Rack2-dev/plugins/<PluginName>`.
The supervisor then sends SIGKILL to `./Rack -d`.
A failed plugin build leaves the current `./Rack -d` process active.

A signal exit from `make run` starts Rack again after the compile stays idle for five seconds.
An exit status 0 stops the supervisor.
A build error stops the supervisor.

A second `make dev` does not start a new supervisor.
The active PID stays in `/tmp/rack-dev-supervisor.pid`.

### Stop local processes

If you stop only `./Rack -d`, the supervisor starts it again.
You must stop the supervisor before you stop `./Rack -d`.

If `/tmp/rack-dev-supervisor.pid` is absent, run only the last command in this list.

- Read the PID in `/tmp/rack-dev-supervisor.pid`.
- Run `kill` on that PID.
- Remove `/tmp/rack-dev-supervisor.pid`.
- Run `pkill -f './Rack -d'`.

Do not quit `/Applications/VCV Rack 2 Free.app`.
This step closes the installed application.



## Sloppy Studio Engineer synthesis library

Sloppy Studio Engineer indexes local synthesis volumes for the `search_library` tool.

Put `.txt`, `.md`, and `.pdf` files in:

`~/Library/Application Support/Rack2-dev/library/`

The plugin creates that folder on load when the folder is absent.
PDF text is extracted on a worker thread with PDFKit.
The extractor writes a sidecar `.slopcache` file keyed by file mtime and size.
Later launches reuse the cache.

Ask or Permute prompts that need research run a local library search.
Matched excerpts appear in a Research step in the Chain of Thought.

### Other commands

- `make debug` starts `./Rack -d` under lldb on macOS, or under gdb on Linux and Windows.
- `make runr` starts `./Rack` without `-d` in the same user directory.
- `make clean` removes `build`, `dist`, the Rack library, and the `Rack` binary.
- `make cleandep` removes the dependency build output.
- `make plugins` builds each plugin in the `plugins` directory.
- `make perf` records `./Rack -d` with `perf` and opens `hotspot`.
- `make valgrind` starts `./Rack -d` under Valgrind.

## Acknowledgments

- [Andrew Belt](https://github.com/AndrewBelt): Lead Rack developer
- [Pyer](https://www.pyer.be/): Module design, component graphics
- [Richie Hindle](http://entrian.com/audio/): Rack developer, bug fixes
- [Grayscale](https://grayscale.info/): Module design, branding
- Christoph Scholtes: [Library reviews](https://github.com/VCVRack/library) and [plugin toolchain](https://github.com/VCVRack/rack-plugin-toolchain)
- Translators
  - German: Stephan Müsch, Norbert Denninger
  - Spanish: Kevin U. Cano Guerra, Coriander V. Pines
  - French: Pyer
  - Italian: Alessandro Paglia
  - Chinese (Simplified): NoiseTone
  - Japanese: [Leo Kuroshita](https://x.com/kurogedelic)
- Rack plugin developers: Authorship shown on each plugin's [VCV Library](https://library.vcvrack.com/) page
- Rack users like you: [Bug reports and feature requests](https://vcvrack.com/support)

## Dependency libraries

- [GLFW](https://www.glfw.org/)
- [GLEW](http://glew.sourceforge.net/)
- [NanoVG](https://github.com/memononen/nanovg)
- [NanoSVG](https://github.com/memononen/nanosvg)
- [oui-blendish](https://hg.sr.ht/~duangle/oui-blendish)
- [osdialog](https://github.com/AndrewBelt/osdialog) (written by Andrew Belt for VCV Rack)
- [ghc::filesystem](https://github.com/gulrak/filesystem)
- [Jansson](https://digip.org/jansson/)
- [libcurl](https://curl.se/libcurl/)
- [OpenSSL](https://www.openssl.org/)
- [Zstandard](https://facebook.github.io/zstd/) (for Rack's `.tar.zstd` patch format)
- [libarchive](https://libarchive.org/) (for Rack's `.tar.zstd` patch format)
- [PFFFT](https://bitbucket.org/jpommier/pffft/)
- [libspeexdsp](https://gitlab.xiph.org/xiph/speexdsp/-/tree/master/libspeexdsp) (for Rack's fixed-ratio resampler)
- [libsamplerate](https://github.com/libsndfile/libsamplerate) (for Rack's variable-ratio resampler)
- [RtMidi](https://www.music.mcgill.ca/~gary/rtmidi/)
- [RtAudio](https://www.music.mcgill.ca/~gary/rtaudio/)
- [Fuzzy Search Database](https://bitbucket.org/j_norberg/fuzzysearchdatabase) (written by Nils Jonas Norberg for VCV Rack's module browser)
- [TinyExpr](https://codeplea.com/tinyexpr) (for math evaluation in parameter context menu)

## Contributions

VCV is unable to accept outside code contributions, but if you wish to contribute to the VCV Rack software, you can:

- Request a feature or report a bug to [VCV Support](https://vcvrack.com/support).
- [Learn about Rack](https://vcvrack.com/manual/) and answer questions in the [VCV communities](https://vcvrack.com/manual/Communities).
- [Develop your own Rack plugin](https://vcvrack.com/manual/PluginDevelopmentTutorial), or help maintain an existing plugin.
- Apply for a [job at VCV](https://vcvrack.com/jobs).
