# camera-benchmark Specification

## Purpose
A reproducible measurement of the camera renderer: a fixed camera sweep rendered synchronously, reported as frame-time statistics and draw counts, so performance changes can be compared on any map.

## Requirements

### Requirement: Camera benchmark command
The editor SHALL provide a `Misc > Benchmark` command. It SHALL render the camera view synchronously, without waiting for idle redraws: first one untimed settling frame at the current view, then frame 0 at the current view, then frames 1-100 at yaw steps of 3.6° from the current angles. The camera's position, pitch, roll and draw mode SHALL be kept. Each timed frame SHALL be measured until the GPU has finished it, with sub-millisecond resolution. Afterwards the camera's angles SHALL be restored.

#### Scenario: Benchmark in lighting mode
- **WHEN** the user runs `Misc > Benchmark` with the camera in lighting mode
- **THEN** the camera renders 101 timed frames from its current position, with its pitch and roll unchanged, and afterwards shows the view it had before

### Requirement: Benchmark from the environment
When `NETRADIANT_CAMERA_BENCHMARK` is `1` and the camera screenshot hook (`NETRADIANT_CAMERA_SCREENSHOT`) is set, the editor SHALL run the benchmark once, from the event loop, after the screenshot is saved, using the view set by `NETRADIANT_CAMERA_ORIGIN` and `NETRADIANT_CAMERA_ANGLES` when they are given. Without the screenshot hook the variable SHALL have no effect.

#### Scenario: Scripted benchmark
- **WHEN** the editor starts with a map, `NETRADIANT_CAMERA_SCREENSHOT` and `NETRADIANT_CAMERA_BENCHMARK=1` set
- **THEN** the screenshot is written and then one benchmark report appears in the console and `radiant.log`

### Requirement: Benchmark report
When the benchmark finishes, the editor SHALL print to the console: the map name, the draw mode, the number of frames, frame 0's time, and the mean, median (the mean of the two middle frames), 95th percentile and maximum frame time in milliseconds over frames 1-100. It SHALL also print frame 0's and the sweep's mean per-frame draw count, and in lighting mode the same two values for light-pass draws, light uploads and shadow regions rendered.

#### Scenario: Report printed
- **WHEN** the benchmark completes
- **THEN** one block of lines with those values appears in the console

#### Scenario: Same view, same counts
- **WHEN** the benchmark is run twice in the same editor session from the same view, with nothing edited in between
- **THEN** the two reports show identical draw counts
