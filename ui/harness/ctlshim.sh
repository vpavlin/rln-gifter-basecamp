#!/bin/bash
# The harness calls "$CTL <session> call …"; drop the session name and use the test session.
shift
exec "${GIFTER_CTL:-$HOME/rln-gifter/test/recv/ctl.sh}" -j "$@"
