# Rollback

Do not reload the old module after phase1 jobs in the same PL session.  Reboot/power-cycle with the unchanged candidate007 SD boot files, then load the preserved original module with the original `scripts/01_load_driver.sh`.  Select the original `$W/bin` and `$W/lib`; no FAT or boot file was replaced by phase1.
