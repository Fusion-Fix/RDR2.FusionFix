call tools\EmbedPDB\EmbedPDB.exe bin\Release\RedDeadRedemption2.FusionFix.asi

powershell -NoProfile -ExecutionPolicy Bypass -File "sign.ps1" -SearchPaths ".\bin\Release\RedDeadRedemption2.FusionFix.asi"

copy bin\Release\RedDeadRedemption2.FusionFix.asi data\plugins\RedDeadRedemption2.FusionFix.asi

7z a "RedDeadRedemption2.FusionFix.zip" ".\data\*" ^
-xr!*\.gitkeep
