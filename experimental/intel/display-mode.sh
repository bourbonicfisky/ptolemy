# Only pass known numeric dimensions to the EFI compiler.
case "${PT_RESOLUTION:-1024x768}" in
    1024x768|1280x720|1280x800|1280x1024|1440x900|1600x900|1920x1080) ;;
    *) echo "Unsupported PT_RESOLUTION" >&2; exit 2 ;;
esac
resolution=${PT_RESOLUTION:-1024x768}
width=${resolution%x*}
height=${resolution#*x}
