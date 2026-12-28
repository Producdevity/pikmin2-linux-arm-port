# Contributing

Bug reports, fixes, device support and performance work are welcome.

## Understand what you submit

Be ready to explain every line you add or remove in your own words. You may use AI assistants:
review what they write as you would anyone else's code, and say in the pull request that you used
one. If you can't explain a change yet, open an issue or a draft pull request and ask.

## What belongs here

The Pikmin 2 port: its platform code, build and packaging. Changes to the decompiled game code go into the
patches in `patches/pikmin2`. Console and SDK behaviour that other ports share belongs in
[Starlet](https://github.com/Producdevity/starlet).

## Pull requests

- Make one change per pull request, small enough to read line by line.
- For a larger feature, open an issue first to agree on the approach.
- Follow the surrounding code.
- Say what the change does and how you tested it. For performance changes, include before and
  after numbers and the device.

## Comments

Write a comment only for something the code can't show: a hardware or format fact, a limit in other
software, or the reason for a choice that looks wrong. Keep it to one line, and prefer a clearer
name. Leave out what the code does, its history and how it was tested.

## Testing

- Install [pre-commit](https://pre-commit.com) and run `pre-commit install` once. `pre-commit run --all-files` checks
  the whole repository.
- Run the host tests described in the [README](README.md#tests).
- Test on a handheld, starting the port from its frontend, and name the device, firmware and GPU
  driver (for example Mali r20p0 or Panfrost).

## Game data

Keep game files out of the repository: disc images, executables, extracted assets, saves,
and code copied from a game or the console SDK.

## License

Contributions are licensed under GPL-3.0, like the port's own code.
