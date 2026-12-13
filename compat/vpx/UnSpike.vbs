' UnSpike.vbs - the Visual Pinball system script for a table driven by UnSpike
' (a Stern SPIKE 2 game running on Windows) instead of Visual PinMAME.
'
' Adapted from spike2-vpx's PADSPIKE2.vbs (MIT, (c) D. Vanderburgh, A. J. Bergh).
' UnSpike's table patcher writes it beside the table it prepares; the table
' loads it in place of controller.vbs + SEGA.VBS:
'
'     ExecuteGlobal GetTextFile("UnSpike.vbs")
'     LoadVPM "01000000", "UnSpike.vbs", 3.10
'
' It loads Visual Pinball's own core.vbs and VPMKeys.vbs (so cvpmBallStack,
' cvpmMagnet, vpmTimer, vpmNudge, vpmFlips and the key handlers all work
' unchanged), then creates UnSpike.Controller (unspike-vpx.dll), which core.vbs
' drives exactly as it would drive VPinMAME.Controller: Switch(n) in,
' ChangedLamps and ChangedSolenoids out. Controller.Run starts the game in
' UnSpike; its screen opens in a window of its own.
'
' NUMBERING. A SPIKE 2 machine has no switch matrix, so every number a table
' script hands the controller is in ONE convention:
'
'     switch   1000 + <SPIKE 2 switch id>
'     lamp     1000 + <node> * 100 + <LED index>
'     solenoid the SMALL number the title's map gives the coil (core.vbs
'              indexes SolCallback(68) and friends by it); the flippers keep
'              core.vbs's sLRFlipper 46 / sLLFlipper 48 / sULFlipper 36.
'
' The constants below are godzilla_le's cabinet (Dim, not Const: another
' title would set its own before LoadVPM).

Option Explicit

' A line in %TEMP%\unspike-vpx.log for each step of the load: a MsgBox stops
' the table, a log does not. The controller's own log is UnSpike's logs\vpx.log.
Sub PadLog(msg)
	On Error Resume Next
	Dim fso, f
	Set fso = CreateObject("Scripting.FileSystemObject")
	Set f = fso.OpenTextFile(fso.GetSpecialFolder(2) & "\unspike-vpx.log", 8, True)
	f.WriteLine Now & " " & msg
	f.Close
	Err.Clear   ' Windows clears Err when a Sub returns, Wine's vbscript (VPX on Linux) doesn't
End Sub

' core.vbs is loaded from LoadVPM, not here: this file runs at the top of the
' table script, before its Consts, and core.vbs's load-time
' IsEmpty(Eval("BallSize")) would bring an undefined BallSize into being - the
' table's own `Const BallSize = 50` a few lines later would then die of "Name
' redefined". controller.vbs + SEGA.VBS load core.vbs from LoadVPM too.
Private Sub LoadCore
	Dim t, e, d   ' Err is read before PadLog, whose return clears it
	On Error Resume Next
	t = GetTextFile("core.vbs")
	e = Err.Number : d = Err.Description
	PadLog "GetTextFile(core.vbs): err=" & e & " " & d & " len=" & Len(t)
	If e Then MsgBox "UnSpike.vbs: GetTextFile(core.vbs) failed: " & d : Exit Sub
	ExecuteGlobal t
	If Err Then MsgBox "UnSpike.vbs: core.vbs raised " & Err.Number & ": " & Err.Description & " (" & Err.Source & ")" : Exit Sub
	t = GetTextFile("VPMKeys.vbs")
	If Err Then MsgBox "UnSpike.vbs: GetTextFile(VPMKeys.vbs) failed: " & Err.Description : Exit Sub
	ExecuteGlobal t
	If Err Then MsgBox "UnSpike.vbs: VPMKeys.vbs raised " & Err.Number & ": " & Err.Description : Exit Sub
	PadLog "core.vbs and VPMKeys.vbs loaded"
End Sub

' ---- what controller.vbs would have defined (the table uses SoundFX and the
' DOF constants). `Controller` itself is core.vbs's Dim.
Const DOFContactors = 1
Const DOFKnocker = 2
Const DOFChimes = 3
Const DOFBell = 4
Const DOFGear = 5
Const DOFShaker = 6
Const DOFFlippers = 7
Const DOFTargets = 8
Const DOFDropTargets = 9
Const DOFOff = 0
Const DOFOn = 1
Const DOFPulse = 2
' ---- the backglass. Under VPinMAME, B2S.Server runs the ROM itself and shows
' the .directb2s. Here `Controller` is UnSpike.Controller, so B2S.Server runs
' beside it as B2SController: controller.vbs's own two-controller (LoadVPMALT)
' way. B2SOn stays False, because `Controller.B2S...` would reach UnSpike's
' controller. PadB2SName is the table's own ROM name, which the patch keeps:
' the backglass and DOF know the table by that name. A table that sets
' B2SOff = True before LoadVPM gets no backglass.
Dim B2SOn : B2SOn = False
Dim B2SOnALT : B2SOnALT = False
Dim B2SController
Dim B2SOff : B2SOff = False
Dim PadB2SName : PadB2SName = ""

' ---- DOF. Under VPinMAME, B2S.Server's DOF plugin hears every solenoid, lamp
' and switch the ROM reports. B2S.Server passes on only the script's own
' `DOF n` calls (E events) from a controller other than VPinMAME. When
' UnSpike hosts DOF itself (Config > DOF), the controller feeds it the
' machine's coils, lamps and switches under the ROM's own numbers, and the
' script's DOF calls go there too. DOF starts before B2S.Server, so it opens
' the cabinet's devices first. PadDOFOn: UnSpike's DOF is up. DOFeffects:
' controller.vbs's sound-or-toy settings (0 sound, 1 toy, 2 both).
Dim DOFeffects(9)
Dim PadDOFOn : PadDOFOn = False
Function SoundFX(Sound, Effect)
	If PadDOFOn And (Effect = 0 Or DOFeffects(Effect) = 1) Then
		SoundFX = ""
	Else
		SoundFX = Sound
	End If
End Function
Function SoundFXDOF(Sound, DOFevent, State, Effect)
	SoundFXDOF = Sound
	If DOFeffects(Effect) = 1 Or DOFeffects(Effect) = 2 Then
		If PadDOFOn And DOFeffects(Effect) = 1 Then SoundFXDOF = ""
		DOF DOFevent, State
	End If
End Function
Function SoundFXDOFALT(Sound, DOFevent, State, Effect)
	SoundFXDOFALT = SoundFXDOF(Sound, DOFevent, State, Effect)
End Function
Sub DOF(DOFevent, State)
	If PadDOFOn Then
		If State = 2 Then
			Controller.PadDOF "E", DOFevent, 1 : Controller.PadDOF "E", DOFevent, 0
		Else
			Controller.PadDOF "E", DOFevent, State
		End If
	ElseIf B2SOnALT Then
		If State = 2 Then
			B2SController.B2SSetData DOFevent, 1 : B2SController.B2SSetData DOFevent, 0
		Else
			B2SController.B2SSetData DOFevent, State
		End If
	End If
End Sub
Sub DOFALT(DOFevent, State) : DOF DOFevent, State : End Sub

' ---- the controller. The VPM version string and the driver version are what
' core.vbs and LoadVPM's callers compare against. GameOnSolenoid is the
' controller's synthetic "flippers armed" solenoid (the map's game_on): with
' UseSolenoids=2 core.vbs flips from the key the moment it is on, as on the
' machine, where the board fires the flipper from its button.
Const GameOnSolenoid = 40
Sub LoadVPM(VPMver, VBSfile, VBSver)
	LoadCore
	Set vpmShowDips = GetRef("padNoDips")
	On Error Resume Next
	Set Controller = CreateObject("UnSpike.Controller")
	Dim e, d : e = Err.Number : d = Err.Description   ' before PadLog clears Err
	PadLog "CreateObject(UnSpike.Controller): err=" & e & " " & d & " IsObject=" & IsObject(Controller)
	If e Then MsgBox "Can't load UnSpike.Controller: in UnSpike, open Config and press Prepare table to register it." & _
		vbNewLine & d
	If VPinMAMEDriverVer < VBSver Or e Then MsgBox "UnSpike.vbs ver " & VBSver & " or higher required."
	PadStartDOF
	PadStartB2S
	vpmSystemHelp = "Stern SPIKE 2 (UnSpike) keys:" & vbNewLine &_
	  vpmKeyName(keyInsertCoin1)  & vbTab & "Left Coin"       & vbNewLine &_
	  vpmKeyName(keyInsertCoin2)  & vbTab & "Center Coin"     & vbNewLine &_
	  vpmKeyName(keyInsertCoin3)  & vbTab & "Right Coin"      & vbNewLine &_
	  vpmKeyName(keyBlack)        & vbTab & "Service Back"    & vbNewLine &_
	  vpmKeyName(keyGreen)        & vbTab & "Service Minus"   & vbNewLine &_
	  vpmKeyName(keyRed)          & vbTab & "Service Plus"    & vbNewLine &_
	  vpmKeyName(keyEnter)        & vbTab & "Service Select"  & vbNewLine &_
	  "Arrow keys"                & vbTab & "Up Minus, Down Plus, Left Back, Right Select" & vbNewLine &_
	  vpmKeyName(keySlamDoorHit)  & vbTab & "Slam Tilt"
End Sub

' ---- cabinet switches, SPIKE 2 godzilla_le ids + 1000
Dim swStartButton   : swStartButton   = 1036  ' Start Button
Dim swTilt          : swTilt          = 1038  ' Tilt Pendulum
Dim swSlamTilt      : swSlamTilt      = 1045  ' Slam Tilt
Dim swCoin1         : swCoin1         = 1039  ' Left Coin
Dim swCoin2         : swCoin2         = 1040  ' Center Coin
Dim swCoin3         : swCoin3         = 1041  ' Right Coin
Dim swLaunch        : swLaunch        = 1034  ' Action Button (ball launch)
Dim swLRFlip        : swLRFlip        = 1059  ' Right Flipper Button
Dim swLLFlip        : swLLFlip        = 1060  ' Left Flipper Button
Dim swULFlip        : swULFlip        = 1061  ' Up Left Flip Button
Dim swURFlip        : swURFlip        = 0     ' none on this title
' the coin door's four service buttons on VPM's 7 8 9 0 (Back, Minus, Plus,
' Select). The numbers are the controller's SERVICE ones: it finds each
' button's id in the title's own switch table.
Dim swSvcBack       : swSvcBack       = 9011  ' Service Back
Dim swSvcMinus      : swSvcMinus      = 9010  ' Service Minus
Dim swSvcPlus       : swSvcPlus       = 9009  ' Service Plus
Dim swSvcSelect     : swSvcSelect     = 9008  ' Service Select
Dim swBlack, swGreen, swRed
' never touch the coin door interlock: open = no 48 V for every coil
Dim swMemoryProtect : swMemoryProtect = 0

' ---- the keyboard. core.vbs's KeyDownHandler/KeyUpHandler call these and
' leave them to the system script; the table script calls the handlers from
' Table1_KeyDown/KeyUp. The upper flipper follows VPMKeys.vbs's
' keyStagedFlipperL, which is the left flipper key unless a table sets it:
' the machine's button closes both switches.
' The arrow keys on the coin door's buttons: Up Minus, Down Plus, Left Back,
' Right Select. An arrow Visual Pinball has for one of its own keys stays its own.
Function PadArrow(ByVal k)
	PadArrow = 0
	Select Case k
		Case 200 PadArrow = 9010   ' Up: Service Minus
		Case 208 PadArrow = 9009   ' Down: Service Plus
		Case 203 PadArrow = 9011   ' Left: Service Back
		Case 205 PadArrow = 9008   ' Right: Service Select
		Case Else Exit Function
	End Select
	Dim n, v
	On Error Resume Next
	For Each n In Array("LeftFlipperKey", "RightFlipperKey", "StagedLeftFlipperKey", "StagedRightFlipperKey", "LeftMagnaSave", "RightMagnaSave", "PlungerKey", "StartGameKey", "AddCreditKey", "AddCreditKey2", "LockbarKey", "LeftTiltKey", "RightTiltKey", "CenterTiltKey", "MechanicalTilt")
		v = Empty : v = Eval(n)
		If v = k Then PadArrow = 0
	Next
	On Error Goto 0
End Function

Function vpmKeyDown(ByVal keycode)
	vpmKeyDown = True ' Assume we handle the key
	Dim stagedFlipperL, stagedFlipperR
	If keyStagedFlipperL & "" = "" Then stagedFlipperL = -1 Else stagedFlipperL = keyStagedFlipperL
	If keyStagedFlipperR & "" = "" Then stagedFlipperR = -1 Else stagedFlipperR = keyStagedFlipperR
	With Controller
		Select Case keycode
			Case LeftFlipperKey
				.Switch(swLLFlip) = True : vpmKeyDown = False : vpmFlips.FlipL True
				If keycode = stagedFlipperL Then
					vpmFlips.FlipUL True
					If vpmFlips.FlipperSolNumber(2) <> 0 Then .Switch(swULFlip) = True
				End If
			Case RightFlipperKey
				.Switch(swLRFlip) = True : vpmKeyDown = False : vpmFlips.FlipR True
				If keycode = stagedFlipperR Then
					vpmFlips.FlipUR True
					If vpmFlips.FlipperSolNumber(3) <> 0 And swURFlip <> 0 Then .Switch(swURFlip) = True
				End If
			Case stagedFlipperL vpmFlips.FlipUL True : If vpmFlips.FlipperSolNumber(2) <> 0 Then .Switch(swULFlip) = True
			Case stagedFlipperR vpmFlips.FlipUR True : If vpmFlips.FlipperSolNumber(3) <> 0 And swURFlip <> 0 Then .Switch(swURFlip) = True
			Case keyInsertCoin1  vpmTimer.AddTimer 750,"vpmTimer.PulseSw swCoin1'" : If Not IsEmpty(Eval("SCoin")) Then Playsound SCoin
			Case keyInsertCoin2  vpmTimer.AddTimer 750,"vpmTimer.PulseSw swCoin2'" : If Not IsEmpty(Eval("SCoin")) Then Playsound SCoin
			Case keyInsertCoin3  vpmTimer.AddTimer 750,"vpmTimer.PulseSw swCoin3'" : If Not IsEmpty(Eval("SCoin")) Then Playsound SCoin
			Case StartGameKey    .Switch(swStartButton) = True
			Case keyBlack        .Switch(swSvcBack)     = True
			Case keyGreen        .Switch(swSvcMinus)    = True
			Case keyRed          .Switch(swSvcPlus)     = True
			Case keyEnter        .Switch(swSvcSelect)   = True
			Case keySlamDoorHit  .Switch(swSlamTilt)    = True
			Case keyBangBack     vpmNudge.DoMechTilt
			Case Else
				If PadArrow(keycode) Then .Switch(PadArrow(keycode)) = True Else vpmKeyDown = False
		End Select
	End With
End Function

Function vpmKeyUp(ByVal keycode)
	vpmKeyUp = True ' Assume we handle the key
	Dim stagedFlipperL, stagedFlipperR
	If keyStagedFlipperL & "" = "" Then stagedFlipperL = -1 Else stagedFlipperL = keyStagedFlipperL
	If keyStagedFlipperR & "" = "" Then stagedFlipperR = -1 Else stagedFlipperR = keyStagedFlipperR
	With Controller
		Select Case keycode
			Case LeftFlipperKey
				.Switch(swLLFlip) = False : vpmKeyUp = False : vpmFlips.FlipL False
				If keycode = stagedFlipperL Then
					vpmFlips.FlipUL False
					If vpmFlips.FlipperSolNumber(2) <> 0 Then .Switch(swULFlip) = False
				End If
			Case RightFlipperKey
				.Switch(swLRFlip) = False : vpmKeyUp = False : vpmFlips.FlipR False
				If keycode = stagedFlipperR Then
					vpmFlips.FlipUR False
					If vpmFlips.FlipperSolNumber(3) <> 0 And swURFlip <> 0 Then .Switch(swURFlip) = False
				End If
			Case stagedFlipperL vpmFlips.FlipUL False : If vpmFlips.FlipperSolNumber(2) <> 0 Then .Switch(swULFlip) = False
			Case stagedFlipperR vpmFlips.FlipUR False : If vpmFlips.FlipperSolNumber(3) <> 0 And swURFlip <> 0 Then .Switch(swURFlip) = False
			Case StartGameKey    .Switch(swStartButton) = False
			Case keyBlack        .Switch(swSvcBack)     = False
			Case keyGreen        .Switch(swSvcMinus)    = False
			Case keyRed          .Switch(swSvcPlus)     = False
			Case keyEnter        .Switch(swSvcSelect)   = False
			Case keySlamDoorHit  .Switch(swSlamTilt)    = False
			Case keyShowOpts     .Pause = True : vpmShowOptions : .Pause = False
			Case keyShowKeys     .Pause = True : vpmShowHelp : .Pause = False
			Case keyAddBall      .Pause = True : vpmAddBall  : .Pause = False
			Case keyReset        .Stop : BeginModal : .Run : vpmTimer.Reset : EndModal
			Case Else
				If PadArrow(keycode) Then .Switch(PadArrow(keycode)) = False Else vpmKeyUp = False
		End Select
	End With
End Function

' ---- the nudge keys (issue #10). Neither this script nor Visual Pinball's
' system scripts nudge: a table nudges from its own Table1_KeyDown. A table
' whose key handler only hands its keys to vpmKeyDown (The Beatles, Godzilla)
' had no nudge at all; its patcher calls this from Table1_KeyDown. The tilt bob
' is vpmNudge.TiltSwitch, as ever (keyBangBack above).
Sub PadNudgeKey(ByVal keycode)
	Select Case keycode
		Case LeftTiltKey   vpmNudge.DoNudge  90, 2
		Case RightTiltKey  vpmNudge.DoNudge 270, 2
		Case CenterTiltKey vpmNudge.DoNudge   0, 2
	End Select
End Sub

' Visual Pinball's ForceDisableB2S setting or the table's B2SOff: no B2S, and
' so (as with controller.vbs) no DOF either
Private Function PadB2SDisabled
	Dim off
	off = 0
	On Error Resume Next
	If VPBuildVersion >= 10704 Then off = CInt(Setting("Controller", "ForceDisableB2S"))
	Err.Clear
	If B2SOff Then off = 1
	PadB2SDisabled = (off <> 0)
End Function

' the name the backglass and DOF know the table by: the ROM's (PadB2SName)
Private Function PadB2SGameName
	On Error Resume Next
	PadB2SGameName = PadB2SName
	If PadB2SGameName = "" Then PadB2SGameName = Eval("cGameName")
	Err.Clear
End Function

' DOF: controller.vbs's sound-or-toy settings, then UnSpike's own DOF host for
' the table's ROM name. UnSpike.Controller answers False when its DOF is off
' (Config > DOF) or cannot start. The script's DOF calls then go to
' B2S.Server, and every sound plays.
Private Sub PadStartDOF
	Dim i, keys, sh, e, dofTable
	keys = Array("", "DOFContactors", "DOFKnocker", "DOFChimes", "DOFBell", "DOFGear", _
		"DOFShaker", "DOFFlippers", "DOFTargets", "DOFDropTargets")
	On Error Resume Next
	Set sh = CreateObject("WScript.Shell")
	For i = 1 To 9
		Err.Clear
		If VPBuildVersion >= 10704 Then
			DOFeffects(i) = CInt(Setting("Controller", keys(i)))
		Else
			DOFeffects(i) = sh.RegRead("HKCU\Software\Visual Pinball\Controller\" & keys(i))
		End If
		If Err Then DOFeffects(i) = Empty   ' unset: sound only, as controller.vbs
	Next
	Err.Clear
	If PadB2SDisabled Then PadLog "DOF: off (ForceDisableB2S or B2SOff)" : Exit Sub
	dofTable = CreateObject("Scripting.FileSystemObject").GetAbsolutePathName(".") & "\" & PadB2SGameName & ".vpx"
	Err.Clear
	PadDOFOn = CBool(Controller.PadDOFInit(PadB2SGameName, dofTable))
	e = Err.Number & " " & Err.Description
	If Err Then PadDOFOn = False
	Err.Clear
	PadLog "DOF: " & PadDOFOn & " for " & PadB2SGameName & " err=" & e
End Sub

' ---- the backglass: B2S.Server beside the controller, unless Visual
' Pinball's ForceDisableB2S setting, the table's B2SOff or UnSpike's Config
' (Controller.PadB2SOff: no backglass while UnSpike hosts DOF) says not.
' Without B2S installed there is no backglass, and nothing else changes.
Private Sub PadStartB2S
	Dim name, e
	On Error Resume Next
	If PadB2SDisabled Then PadLog "B2S.Server: off (ForceDisableB2S or B2SOff)" : Exit Sub
	If CBool(Controller.PadB2SOff) Then
		Err.Clear
		PadLog "B2S.Server: off (UnSpike's Config)"
		Exit Sub
	End If
	Err.Clear
	name = PadB2SGameName
	Set B2SController = CreateObject("B2S.Server")
	If Err Then PadLog "B2S.Server: none (" & Err.Description & ") - no backglass" : Err.Clear : Exit Sub
	B2SController.B2SName = name
	B2SController.Run
	e = Err.Number & " " & Err.Description   ' PadLog's return clears Err
	If Err = 0 Then B2SOnALT = True
	Err.Clear
	PadLog "B2S.Server: started as " & name & " err=" & e
End Sub

' the table's exit sub calls this beside Controller.Stop (the patch puts it there)
Sub PadStopB2S
	On Error Resume Next
	If IsObject(B2SController) Then B2SController.Stop
	B2SOnALT = False
	If PadDOFOn Then Controller.PadDOFFinish
	PadDOFOn = False
	Err.Clear
End Sub

' no DIP switches on a SPIKE 2 machine: its settings are the game's own menu
' (vpmShowDips is core.vbs's Dim, so LoadVPM points it here after LoadCore)
Private Sub padNoDips : End Sub
