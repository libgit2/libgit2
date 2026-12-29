#!/bin/sh

set -ex

brew tap-new $USER/local-tap
brew tap --force homebrew/core
brew extract --version=1.21.0 hyperfine $USER/local-tap
brew install $USER/local-tap/hyperfine@1.21.0
