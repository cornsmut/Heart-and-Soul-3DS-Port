GoldenrodCity_PokemonCenter_hns_MapScripts::
	map_script MAP_SCRIPT_ON_FRAME_TABLE, GoldenrodCity_PokemonCenter_hns_OnFrame
	map_script MAP_SCRIPT_ON_WARP_INTO_MAP_TABLE, GoldenrodCity_PokemonCenter_hns_OnWarp
	map_script MAP_SCRIPT_ON_TRANSITION, GoldenrodCity_PokemonCenter_OnTransition
	.byte 0

GoldenrodCity_PokemonCenter_OnTransition::
	setrespawn HEAL_LOCATION_GOLDENROD_CITY_HNS
	end

GoldenrodCity_PokemonCenter_hns_OnWarp:
	map_script_2 VAR_CABLE_CLUB_STATE, USING_TRADE_CENTER, GoldenrodCity_PokemonCenter_hns_OnWarp_Nop
	map_script_2 VAR_CABLE_CLUB_STATE, USING_SINGLE_BATTLE, GoldenrodCity_PokemonCenter_hns_OnWarp_Nop
	map_script_2 VAR_CABLE_CLUB_STATE, USING_DOUBLE_BATTLE, GoldenrodCity_PokemonCenter_hns_OnWarp_Nop
	.2byte 0

GoldenrodCity_PokemonCenter_hns_OnWarp_Nop::
	end

GoldenrodCity_PokemonCenter_hns_OnFrame:
	map_script_2 VAR_CABLE_CLUB_STATE, USING_TRADE_CENTER, GoldenrodCity_PokemonCenter_hns_ExitLinkRoom
	map_script_2 VAR_CABLE_CLUB_STATE, USING_SINGLE_BATTLE, GoldenrodCity_PokemonCenter_hns_ExitLinkRoom
	map_script_2 VAR_CABLE_CLUB_STATE, USING_DOUBLE_BATTLE, GoldenrodCity_PokemonCenter_hns_ExitLinkRoom
	.2byte 0

GoldenrodCity_PokemonCenter_hns_ExitLinkRoom::
	lockall
	special CloseLink
.ifdef PLATFORM_3DS
	special EndLocalLinkSession
.endif
	setvar VAR_CABLE_CLUB_STATE, 0
	erasebox 0, 0, 29, 19
	releaseall
	end

GoldenrodCity_PokemonCenter_EventScript_LinkNpc::
	lock
	faceplayer
	copyvar VAR_0x8007, VAR_LAST_TALKED
	msgbox GoldenrodCity_PokemonCenter_LinkNpc_Text_Intro, MSGBOX_DEFAULT
	multichoice 0, 0, MULTI_LINK_SERVICES_HNS, FALSE
	switch VAR_RESULT
	case 0, GoldenrodCity_PokemonCenter_EventScript_ChooseTrade
	case 1, GoldenrodCity_PokemonCenter_EventScript_ChooseBattle
	case 2, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_Decline
	case MULTI_B_PRESSED, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_Decline
	end

GoldenrodCity_PokemonCenter_EventScript_ChooseTrade::
	helpwindow HELP_TRADE_WINDOW
	delay 30
	call CableClub_EventScript_CheckPartyTradeRequirements
	goto_if_eq VAR_RESULT, 0, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_End
	call Common_EventScript_SaveGame
	goto_if_eq VAR_RESULT, 0, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_End
	message gText_PleaseWaitForLink
	waitmessage
.ifdef PLATFORM_3DS
	@ No link cable: the trade runs over the Wireless Adapter the 3DS's local
	@ wireless stands in for, between the systems in one session.
	@ Over the home Wi-Fi network, or the systems' own local wireless.
	@ Local wireless only for now (the user's choice, 2026-11-18: it ran at
	@ full speed where the home network ran at a quarter of it). The Wi-Fi
	@ transport stays in the port for the mGBA link; to offer it again, ask
	@ with GoldenrodCity_PokemonCenter_LinkNpc_Text_UseWifi (MSGBOX_YESNO)
	@ and copy VAR_RESULT to VAR_0x8005.
	setvar VAR_0x8005, FALSE
	message gText_PleaseWaitForLink
	waitmessage
	special StartLocalLinkSession
	waitstate
	goto_if_eq VAR_RESULT, LOCAL_SESSION_NO_WIFI, GoldenrodCity_PokemonCenter_EventScript_NoWifi
	goto_if_ne VAR_RESULT, LOCAL_SESSION_IN, GoldenrodCity_PokemonCenter_EventScript_NoLocalSession
	@ Sets the game up for the adapter, as the Direct Corner's attendant does.
	specialvar VAR_RESULT, IsWirelessAdapterConnected
	goto_if_eq VAR_RESULT, FALSE, GoldenrodCity_PokemonCenter_EventScript_NoLocalSession
	setvar VAR_0x8004, LINK_GROUP_TRADE
	goto GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader
.endif
	special TryTradeLinkup
	waitstate
	goto_if_eq VAR_RESULT, LINKUP_SUCCESS, GoldenrodCity_PokemonCenter_EventScript_EnterTradeRoom
	goto_if_eq VAR_RESULT, LINKUP_SOMEONE_NOT_READY, CableClub_EventScript_AbortLinkSomeoneNotReady
	goto_if_eq VAR_RESULT, LINKUP_DIFF_SELECTIONS, CableClub_EventScript_AbortLinkDifferentSelections
	goto_if_eq VAR_RESULT, LINKUP_WRONG_NUM_PLAYERS, CableClub_EventScript_AbortLinkIncorrectNumberOfParticipants
	goto_if_eq VAR_RESULT, LINKUP_FAILED, CableClub_EventScript_AbortLink
	goto_if_eq VAR_RESULT, LINKUP_CONNECTION_ERROR, CableClub_EventScript_AbortLinkConnectionError
	goto_if_eq VAR_RESULT, LINKUP_PLAYER_NOT_READY, CableClub_EventScript_AbortLinkPlayerNotReady
	goto_if_eq VAR_RESULT, LINKUP_PARTNER_NOT_READY, CableClub_EventScript_AbortLinkOtherTrainerNotReady
	end

.ifdef PLATFORM_3DS
@ Trade and battles alike from here: VAR_0x8004 holds the link group.
GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader::
	message CableClub_Text_ChooseGroupLeaderOfTwo
	waitmessage
	multichoice 16, 6, MULTI_LINK_LEADER, FALSE
	switch VAR_RESULT
	case 0, GoldenrodCity_PokemonCenter_EventScript_JoinLinkGroup
	case 1, GoldenrodCity_PokemonCenter_EventScript_LeadLinkGroup
	case 2, GoldenrodCity_PokemonCenter_EventScript_AbortLocalLink
	case MULTI_B_PRESSED, GoldenrodCity_PokemonCenter_EventScript_AbortLocalLink
	end

GoldenrodCity_PokemonCenter_EventScript_LeadLinkGroup::
	call CableClub_EventScript_TryBecomeLinkLeader
	goto_if_eq VAR_RESULT, LINKUP_SUCCESS, GoldenrodCity_PokemonCenter_EventScript_EnterWirelessLinkRoom
	goto_if_eq VAR_RESULT, LINKUP_FAILED, GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader
	goto_if_eq VAR_RESULT, LINKUP_RETRY_ROLE_ASSIGN, GoldenrodCity_PokemonCenter_EventScript_LeadLinkGroup
	special CloseLink
	special EndLocalLinkSession
	release
	end

GoldenrodCity_PokemonCenter_EventScript_JoinLinkGroup::
	call CableClub_EventScript_TryJoinLinkGroup
	goto_if_eq VAR_RESULT, LINKUP_SUCCESS, GoldenrodCity_PokemonCenter_EventScript_EnterWirelessLinkRoom
	goto_if_eq VAR_RESULT, LINKUP_FAILED, GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader
	goto_if_eq VAR_RESULT, LINKUP_RETRY_ROLE_ASSIGN, GoldenrodCity_PokemonCenter_EventScript_JoinLinkGroup
	special CloseLink
	special EndLocalLinkSession
	release
	end

@ The link is up: the game warps both players to the trade room or the
@ Colosseum once this script stops (union_room.c
@ Task_RunScriptAndFadeToActivity, Task_StartActivity).
GoldenrodCity_PokemonCenter_EventScript_EnterWirelessLinkRoom::
	messageautoscroll CableClub_Text_DirectYouToYourRoom
	waitmessage
	delay 60
	closemessage
	release
	waitstate
	end

GoldenrodCity_PokemonCenter_EventScript_AbortLocalLink::
	special CloseLink
	special EndLocalLinkSession
	msgbox CableClub_Text_PleaseVisitAgain, MSGBOX_DEFAULT
	release
	end

GoldenrodCity_PokemonCenter_EventScript_NoWifi::
	special CloseLink
	special EndLocalLinkSession
	msgbox GoldenrodCity_PokemonCenter_LinkNpc_Text_NoWifi, MSGBOX_DEFAULT
	release
	end

GoldenrodCity_PokemonCenter_LinkNpc_Text_UseWifi:
	.string "Link over your home Wi-Fi network?\n"
	.string "NO uses local wireless instead.$"

GoldenrodCity_PokemonCenter_LinkNpc_Text_NoWifi:
	.string "This system isn't connected to a\n"
	.string "Wi-Fi network.\p"
	.string "Connect it in System Settings, or\n"
	.string "choose local wireless.$"

GoldenrodCity_PokemonCenter_EventScript_NoLocalSession::
	special CloseLink
	special EndLocalLinkSession
	msgbox GoldenrodCity_PokemonCenter_LinkNpc_Text_NoLocalSession, MSGBOX_DEFAULT
	release
	end

GoldenrodCity_PokemonCenter_LinkNpc_Text_NoLocalSession:
	.string "The link could not be started.\p"
	.string "Both systems need the same version\n"
	.string "of the game, with wireless turned on.$"
.endif

GoldenrodCity_PokemonCenter_EventScript_EnterTradeRoom::
	setvar VAR_CABLE_CLUB_STATE, USING_TRADE_CENTER
	closemessage
	release
	setdynamicwarp MAP_GOLDENROD_CITY_POKEMON_CENTER_HNS, 255, 14, 6
	setwarp MAP_TRADE_CENTER_HNS, 5, 8
	special DoCableClubWarp
	waitstate
	end

GoldenrodCity_PokemonCenter_EventScript_ChooseBattle::
	helpwindow HELP_TRADE_WINDOW
	msgbox GoldenrodCity_PokemonCenter_LinkNpc_Text_BattleMode, MSGBOX_DEFAULT
	multichoice 0, 0, MULTI_BATTLE_MODE_HNS, FALSE
	switch VAR_RESULT
	case 0, GoldenrodCity_PokemonCenter_EventScript_SingleBattle
	case 1, GoldenrodCity_PokemonCenter_EventScript_DoubleBattle
	case 2, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_Decline
	case MULTI_B_PRESSED, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_Decline
	end

GoldenrodCity_PokemonCenter_EventScript_SingleBattle::
	setvar VAR_0x8004, USING_SINGLE_BATTLE
	goto GoldenrodCity_PokemonCenter_EventScript_TryEnterColosseum
	end

GoldenrodCity_PokemonCenter_EventScript_DoubleBattle::
	special HasEnoughMonsForDoubleBattle
	goto_if_ne VAR_RESULT, PLAYER_HAS_TWO_USABLE_MONS, GoldenrodCity_PokemonCenter_EventScript_NeedTwoMons
	setvar VAR_0x8004, USING_DOUBLE_BATTLE
	goto GoldenrodCity_PokemonCenter_EventScript_TryEnterColosseum
	end

GoldenrodCity_PokemonCenter_EventScript_NeedTwoMons::
	msgbox CableClub_Text_NeedTwoMonsForDoubleBattle, MSGBOX_DEFAULT
	goto GoldenrodCity_PokemonCenter_EventScript_ChooseBattle
	end

GoldenrodCity_PokemonCenter_EventScript_TryEnterColosseum::
	call Common_EventScript_SaveGame
	goto_if_eq VAR_RESULT, 0, GoldenrodCity_PokemonCenter_EventScript_LinkNpc_End
	message gText_PleaseWaitForLink
	waitmessage
.ifdef PLATFORM_3DS
	@ No link cable: the battle runs over the Wireless Adapter the 3DS's local
	@ wireless stands in for, as the trade does (above), and the game's own
	@ wireless battle from there: the Colosseum, the players' spots, the
	@ battle and the save after it are the Direct Corner's.
	setvar VAR_0x8005, FALSE
	special StartLocalLinkSession
	waitstate
	goto_if_eq VAR_RESULT, LOCAL_SESSION_NO_WIFI, GoldenrodCity_PokemonCenter_EventScript_NoWifi
	goto_if_ne VAR_RESULT, LOCAL_SESSION_IN, GoldenrodCity_PokemonCenter_EventScript_NoLocalSession
	specialvar VAR_RESULT, IsWirelessAdapterConnected
	goto_if_eq VAR_RESULT, FALSE, GoldenrodCity_PokemonCenter_EventScript_NoLocalSession
	@ VAR_0x8004 holds the room the cable's linkup wants (USING_*); the
	@ wireless one wants the link group.
	goto_if_eq VAR_0x8004, USING_DOUBLE_BATTLE, GoldenrodCity_PokemonCenter_EventScript_WirelessDoubleBattle
	setvar VAR_0x8004, LINK_GROUP_SINGLE_BATTLE
	goto GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader
.endif
	special TryBattleLinkup
	waitstate
	goto_if_eq VAR_RESULT, LINKUP_SUCCESS, GoldenrodCity_PokemonCenter_EventScript_EnterColosseum
	goto_if_eq VAR_RESULT, LINKUP_SOMEONE_NOT_READY, CableClub_EventScript_AbortLinkSomeoneNotReady
	goto_if_eq VAR_RESULT, LINKUP_DIFF_SELECTIONS, CableClub_EventScript_AbortLinkDifferentSelections
	goto_if_eq VAR_RESULT, LINKUP_WRONG_NUM_PLAYERS, CableClub_EventScript_AbortLinkIncorrectNumberOfBattlers
	goto_if_eq VAR_RESULT, LINKUP_FAILED, CableClub_EventScript_AbortLink
	goto_if_eq VAR_RESULT, LINKUP_CONNECTION_ERROR, CableClub_EventScript_AbortLinkConnectionError
	end

.ifdef PLATFORM_3DS
GoldenrodCity_PokemonCenter_EventScript_WirelessDoubleBattle::
	setvar VAR_0x8004, LINK_GROUP_DOUBLE_BATTLE
	goto GoldenrodCity_PokemonCenter_EventScript_ChooseLinkLeader
.endif

GoldenrodCity_PokemonCenter_EventScript_EnterColosseum::
	special HealPlayerParty
	special SavePlayerParty
	special LoadPlayerBag
	copyvar VAR_CABLE_CLUB_STATE, VAR_0x8004
	closemessage
	release
	setdynamicwarp MAP_GOLDENROD_CITY_POKEMON_CENTER_HNS, 255, 14, 6
	setwarp MAP_BATTLE_COLOSSEUM_2P_HNS, 6, 8
	special DoCableClubWarp
	waitstate
	end

GoldenrodCity_PokemonCenter_EventScript_LinkNpc_Decline::
	msgbox GoldenrodCity_PokemonCenter_LinkNpc_Text_Goodbye, MSGBOX_NPC
	end

GoldenrodCity_PokemonCenter_EventScript_LinkNpc_End::
	release
	end

GoldenrodCity_PokemonCenter_LinkNpc_Text_Intro:
	.string "LINK CORNER\p"
	.string "SELECT LINK TYPE.$"

GoldenrodCity_PokemonCenter_LinkNpc_Text_BattleMode:
	.string "SELECT BATTLE TYPE.$"

GoldenrodCity_PokemonCenter_LinkNpc_Text_Goodbye:
	.string "GOODBYE.$"

GoldenrodCity_PokemonCenter_EventScript_LinkExplainerNpc::
	msgbox GoldenrodCity_PokemonCenter_Text_LinkExplainer, MSGBOX_NPC
	end

GoldenrodCity_PokemonCenter_Text_LinkExplainer:
	.string "You can use this machine to trade\n"
	.string "or battle with other local players.\p"
	.string "Isn't technology wonderful?$"

GoldenrodCity_PokemonCenter_EventScript_GbaKid1::
	lock
	faceplayer
	msgbox GoldenrodCity_PokemonCenter_GameboyKidText1, MSGBOX_DEFAULT
	closemessage
	release
	end

GoldenrodCity_PokemonCenter_EventScript_GbaKid2::
	lock
	faceplayer
	msgbox GoldenrodCity_PokemonCenter_GameboyKidText2, MSGBOX_DEFAULT
	closemessage
	release
	end

GoldenrodCity_PokemonCenter_EventScript_Granny::
	lock
	faceplayer
	msgbox GoldenrodCity_PokemonCenter_GrannyText, MSGBOX_DEFAULT
	closemessage
	release
	end

GoldenrodCity_PokemonCenter_EventScript_Lass::
	lock
	faceplayer
	msgbox GoldenrodCity_PokemonCenter_LassText, MSGBOX_DEFAULT
	closemessage
	release
	end

GoldenrodCity_PokemonCenter_GrannyText:
    .string "I just love living in the big city!\n"
    .string "I moved here when I was a young\l"
    .string "trainer, like you!$"

GoldenrodCity_PokemonCenter_GameboyKidText1:
    .string "This is a special POKéMON CENTER.\n"
    .string "The roof is made of gold!$"

GoldenrodCity_PokemonCenter_GameboyKidText2:
    .string "I told my brother that the roof is\n"
    .string "made of real gold. He'll believe\l"
	.string "anything!$"

GoldenrodCity_PokemonCenter_LassText:
    .string "A higher level POKéMON doesn't\n"
    .string "always win.\p"
    .string "After all, it may have a type\n"
    .string "disadvantage.\p"
    .string "I don't think there is a single\n"
    .string "POKéMON that is the toughest.$"

GoldenrodPokeCenter_LinkReceptionistPleaseAcceptGSBallText:
    .string "{PLAYER}, isn't it?\p"
    .string "Congratulations!\p"
    .string "As a special deal, a GS BALL has\n"
    .string "been sent just for you!\p"
    .string "Please accept it!$"

GoldenrodPokeCenter_LinkReceptionistPleaseDoComeAgainText:
    .string "Please do come again!$"

GoldenrodCity_PokemonCenter_PokefanFDoYouHaveEonMailText:
    .string "Oh my, your pack looks so heavy!\p"
    .string "Oh! Do you happen to have\n"
    .string "something named EON MAIL?\p"
    .string "My daughter is after one.\p"
    .string "You can part with one, can't you?$"

GoldenrodCity_PokemonCenter_AskGiveAwayAnEonMailText:
    .string "Give away an EON MAIL?$"

GoldenrodCity_PokemonCenter_PokefanFThisIsForYouText:
    .string "Oh, that's great! Thank you,\n"
    .string "honey!\p"
    .string "Here, this is for you in return!$"

GoldenrodCity_PokemonCenter_PokefanFDaughterWillBeDelightedText:
    .string "My daughter will be delighted!$"

GoldenrodCity_PokemonCenter_PokefanFTooBadText:
    .string "Oh? You don't have one? Too bad.$"

GoldenrodCity_PokemonCenter_PokefanFAnotherTimeThenText:
    .string "Oh… Well, another time, then.$"

GoldenrodCity_PokemonCenter_PlayerGaveAwayTheEonMailText:
    .string "{PLAYER} gave away the EON MAIL.$"
