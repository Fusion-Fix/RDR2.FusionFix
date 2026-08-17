call tools\EmbedPDB\EmbedPDB.exe bin\Release\RDR2.FusionFix.asi

powershell -NoProfile -ExecutionPolicy Bypass -File "sign.ps1" -SearchPaths ".\bin\Release\RDR2.FusionFix.asi"

copy bin\Release\RDR2.FusionFix.asi data\plugins\RDR2.FusionFix.asi

7z a "RDR2.FusionFix.zip" ".\data\*" ^
-xr!*\.gitkeep
