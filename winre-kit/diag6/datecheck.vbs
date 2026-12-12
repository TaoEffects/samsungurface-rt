' Code de sortie 1 si l'horloge WinRE est anterieure au 10/12/2026.
WScript.Echo "Horloge WinRE : " & Now
If Now < DateSerial(2026, 12, 10) Then
  WScript.Echo "=> anterieure au 10/12/2026 : reglage au 12-12-2026"
  WScript.Quit 1
End If
WScript.Quit 0
