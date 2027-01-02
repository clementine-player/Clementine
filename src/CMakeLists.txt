
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Woverloaded-virtual -Wall -Wno-sign-compare -Wno-deprecated-declarations -Wno-unused-local-typedefs -Wno-maybe-uninitialized")

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # using regular Clang or AppleClang
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-unused-private-field -Wno-unknown-warning-option")
endif()

option(BUILD_WERROR "Build with -Werror" ON)

if(BUILD_WERROR)
  if (LINUX)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Werror")
  endif (LINUX)
endif(BUILD_WERROR)

# GCC 15 miscomputes a bound (18446744073709551608, i.e. -8 as unsigned)
# from pointer arithmetic on an empty container inside boost::multi_index's
# bucket_array constructor, inlined into MergedProxyModelPrivate's
# constructor - a known class of GCC false positive in heavily-templated
# code, not a real bug. It's flagged under more than one warning name
# (seen so far: -Wstringop-overflow, -Warray-bounds), so more may surface.
# Scoped to just this file for normal compiles...
set_source_files_properties(core/mergedproxymodel.cpp PROPERTIES
  COMPILE_OPTIONS "-Wno-stringop-overflow;-Wno-array-bounds")
# ...but distro-hardened Linux builds (e.g. Fedora's rpmbuild specs) also
# enable LTO, which re-diagnoses the same inlined code at the final link
# step using the linker's own flags - not the per-file COMPILE_OPTIONS
# above - so the suppression has to be repeated here too, or LTO relinking
# fails with the identical error despite every object file having compiled
# cleanly.
if (LINUX)
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wno-stringop-overflow -Wno-array-bounds")
endif (LINUX)

include_directories(${CMAKE_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR})

# Activate fast QString concatenation
add_definitions(-DQT_USE_QSTRINGBUILDER)
add_definitions(-DQT_NO_URL_CAST_FROM_STRING)
add_definitions(-DBOOST_BIND_NO_PLACEHOLDERS)

include_directories(${CMAKE_BINARY_DIR})
include_directories(${GLIB_INCLUDE_DIRS})
include_directories(${LIBXML_INCLUDE_DIRS})
include_directories(${GOBJECT_INCLUDE_DIRS})
include_directories(${QTSINGLEAPPLICATION_INCLUDE_DIRS})
include_directories(${QXT_INCLUDE_DIRS})
include_directories(${CHROMAPRINT_INCLUDE_DIRS})
include_directories(${MYGPOQT5_INCLUDE_DIRS})

if (HAVE_VISUALISATIONS)
  find_package(OpenGL REQUIRED)
  include_directories(${OPENGL_INCLUDE_DIR})
endif(HAVE_VISUALISATIONS)


include_directories(${CMAKE_SOURCE_DIR}/ext/libclementine-common)
include_directories(${CMAKE_SOURCE_DIR}/ext/libclementine-tagreader)
include_directories(${CMAKE_BINARY_DIR}/ext/libclementine-tagreader)
include_directories(${CMAKE_SOURCE_DIR}/ext/libclementine-remote)
include_directories(${CMAKE_BINARY_DIR}/ext/libclementine-remote)

if(HAVE_TRANSLATIONS)
  include(../cmake/Translations.cmake)
endif(HAVE_TRANSLATIONS)

set(SOURCES
  airplay/airplaycrypto.cpp
  airplay/airplaydevice.cpp
  airplay/airplaydiscovery.cpp
  airplay/airplayengine.cpp
  airplay/airplayplist.cpp
  airplay/airplayrtspconnection.cpp
  airplay/airplaysession.cpp
  airplay/airplaysink.cpp
  airplay/airplaysrp.cpp
  airplay/airplaystream.cpp
  airplay/airplaydmap.cpp
  airplay/airplaytlv8.cpp

  analyzers/analyzerbase.cpp
  analyzers/analyzercontainer.cpp
  analyzers/baranalyzer.cpp
  analyzers/blockanalyzer.cpp
  analyzers/boomanalyzer.cpp
  analyzers/rainbowanalyzer.cpp
  analyzers/sonogram.cpp
  analyzers/turbine.cpp
  analyzers/fht.cpp
  analyzers/glanalyzer.cpp
  analyzers/glanalyzer2.cpp
  analyzers/glanalyzer3.cpp
  analyzers/glbase.cpp
  analyzers/glport.cpp

  chromecast/castchannel.cpp
  chromecast/castdevice.cpp
  chromecast/castdiscovery.cpp
  chromecast/castmediaplayer.cpp
  chromecast/chromecastengine.cpp

  core/appearance.cpp
  core/application.cpp
  core/backgroundstreams.cpp
  core/breadcrumbs.cpp
  core/commandlineoptions.cpp
  core/crashreporting.cpp
  core/database.cpp
  core/deletefiles.cpp
  core/filesystemmusicstorage.cpp
  core/filesystemwatcherinterface.cpp
  core/globalshortcutbackend.cpp
  core/globalshortcuts.cpp
  core/gnomeglobalshortcutbackend.cpp
  core/kglobalaccelglobalshortcutbackend.cpp
  core/machinedefaults.cpp
  core/mergedproxymodel.cpp
  core/metatypes.cpp
  core/multisortfilterproxy.cpp
  core/musicstorage.cpp
  core/network.cpp
  core/networkproxyfactory.cpp
  core/organise.cpp
  core/organiseformat.cpp
  core/player.cpp
  core/qtfslistener.cpp
  core/qxtglobalshortcutbackend.cpp
  core/scopedtransaction.cpp
  core/settingsprovider.cpp
  core/signalchecker.cpp
  core/sleepinhibitor.cpp
  core/song.cpp
  core/songloader.cpp
  core/songpathparser.cpp
  core/strictmode.cpp
  core/stylesheetloader.cpp
  core/tagreaderclient.cpp
  core/taskmanager.cpp
  core/thread.cpp
  core/urlhandler.cpp
  core/utilities.cpp
  core/waylandsession.cpp

  covers/albumcoverexporter.cpp
  covers/albumcoverfetcher.cpp
  covers/albumcoverfetchersearch.cpp
  covers/albumcoverloader.cpp
  covers/discogscoverprovider.cpp
  covers/coverexportrunnable.cpp
  covers/coverprovider.cpp
  covers/coverproviders.cpp
  covers/coversearchstatistics.cpp
  covers/coversearchstatisticsdialog.cpp
  covers/currentartloader.cpp
  covers/kittenloader.cpp
  covers/musicbrainzcoverprovider.cpp

  devices/connecteddevice.cpp
  devices/devicedatabasebackend.cpp
  devices/devicelister.cpp
  devices/devicemanager.cpp
  devices/deviceproperties.cpp
  devices/devicestatefiltermodel.cpp
  devices/deviceview.cpp
  devices/deviceviewcontainer.cpp
  devices/remotesongsmodel.cpp
  devices/syncedmusicdialog.cpp
  devices/synctodevicemenu.cpp
  devices/filesystemdevice.cpp
  devices/remotedevicelister.cpp
  devices/deviceinfo.cpp

  engines/devicefinder.cpp
  engines/enginebase.cpp
  engines/enginerouter.cpp
  engines/gstdecodeaudioonly.cpp
  engines/gstengine.cpp
  engines/gstenginedebug.cpp
  engines/gstenginepipeline.cpp
  engines/gstelementdeleter.cpp
  engines/gstpipelinebase.cpp
  engines/pipelineview.cpp

  globalsearch/digitallyimportedsearchprovider.cpp
  globalsearch/globalsearch.cpp
  globalsearch/globalsearchitemdelegate.cpp
  globalsearch/globalsearchmodel.cpp
  globalsearch/globalsearchsettingspage.cpp
  globalsearch/globalsearchsortmodel.cpp
  globalsearch/globalsearchview.cpp
  globalsearch/icecastsearchprovider.cpp
  globalsearch/librarysearchprovider.cpp
  globalsearch/savedradiosearchprovider.cpp
  globalsearch/searchprovider.cpp
  globalsearch/searchproviderstatuswidget.cpp
  globalsearch/simplesearchprovider.cpp
  globalsearch/somafmsearchprovider.cpp
  globalsearch/intergalacticfmsearchprovider.cpp
  globalsearch/radiobrowsersearchprovider.cpp
  globalsearch/suggestionwidget.cpp
  globalsearch/urlsearchprovider.cpp

  internet/core/cloudfilesearchprovider.cpp
  internet/core/cloudfileservice.cpp
  internet/digitally/digitallyimportedclient.cpp
  internet/digitally/digitallyimportedservicebase.cpp
  internet/digitally/digitallyimportedsettingspage.cpp
  internet/digitally/digitallyimportedurlhandler.cpp
  internet/icecast/icecastbackend.cpp
  internet/icecast/icecastfilterwidget.cpp
  internet/icecast/icecastmodel.cpp
  internet/icecast/icecastservice.cpp
  internet/core/internetmodel.cpp
  internet/core/internetplaylistitem.cpp
  internet/core/internetservice.cpp
  internet/core/internetsettingscategory.cpp
  internet/core/internetshowsettingspage.cpp
  internet/core/internetview.cpp
  internet/core/internetviewcontainer.cpp
  internet/jamendo/jamendoservice.cpp
  internet/jamendo/jamendourlhandler.cpp
  internet/core/localredirectserver.cpp
  internet/magnatune/magnatunedownloaddialog.cpp
  internet/magnatune/magnatuneplaylistitem.cpp
  internet/magnatune/magnatuneservice.cpp
  internet/magnatune/magnatunesettingspage.cpp
  internet/magnatune/magnatuneurlhandler.cpp
  internet/core/oauthenticator.cpp
  internet/internetradio/savedradio.cpp
  internet/somafm/somafmservice.cpp
  internet/somafm/somafmurlhandler.cpp
  internet/intergalacticfm/intergalacticfmservice.cpp
  internet/intergalacticfm/intergalacticfmurlhandler.cpp
  internet/plex/plexauthenticator.cpp
  internet/plex/plexlibraryscanner.cpp
  internet/plex/plexnotificationlistener.cpp
  internet/plex/plexparser.cpp
  internet/plex/plexplaybackreporter.cpp
  internet/plex/plexservice.cpp
  internet/plex/plexsettingspage.cpp
  internet/plex/plexurlhandler.cpp
  internet/radiobrowser/radiobrowserservice.cpp
  internet/radiobrowser/radiobrowsersettingspage.cpp
  internet/radiobrowser/radiobrowserurlhandler.cpp
  internet/subsonic/subsonicservice.cpp
  internet/subsonic/subsonicsettingspage.cpp
  internet/subsonic/subsonicurlhandler.cpp
  internet/subsonic/subsonicdynamicplaylist.cpp

  library/groupbydialog.cpp
  library/library.cpp
  library/librarybackend.cpp
  library/librarydirectorymodel.cpp
  library/libraryfilterwidget.cpp
  library/librarymodel.cpp
  library/librarysyncsource.cpp
  library/libraryplaylistitem.cpp
  library/libraryquery.cpp
  library/librarysettingspage.cpp
  library/libraryview.cpp
  library/libraryviewcontainer.cpp
  library/librarytagprefetcher.cpp
  library/librarywatcher.cpp
  library/savedgroupingmanager.cpp
  library/sqlrow.cpp

  musicbrainz/acoustidclient.cpp
  musicbrainz/chromaprinter.cpp
  musicbrainz/musicbrainzclient.cpp
  musicbrainz/tagfetcher.cpp

  networkremote/authattemptlimiter.cpp
  networkremote/incomingdataparser.cpp
  networkremote/internetbrowser.cpp
  networkremote/networkremote.cpp
  networkremote/networkremotehelper.cpp
  networkremote/outgoingdatacreator.cpp
  networkremote/pairing/pairinglink.cpp
  networkremote/pairing/remotekeys.cpp
  networkremote/pairing/remotepairing.cpp
  networkremote/pairing/remotetls.cpp
  networkremote/push/pushnudge.cpp
  networkremote/push/pushsender.cpp
  networkremote/push/synceditwaker.cpp
  networkremote/push/webpush.cpp
  networkremote/remoteartistimages.cpp
  networkremote/remoteclient.cpp
  networkremote/remotecovers.cpp
  networkremote/remotefiles.cpp
  networkremote/remotesongloader.cpp
  networkremote/remotesmartplaylists.cpp
  networkremote/songsender.cpp
  networkremote/streaming/convertresponder.cpp
  networkremote/streaming/directresponder.cpp
  networkremote/streaming/relayresponder.cpp
  networkremote/streaming/mediahttpserver.cpp
  networkremote/streaming/pipelineresponder.cpp
  networkremote/streaming/remoteengine.cpp
  networkremote/streaming/rendererregistry.cpp
  networkremote/streaming/eventcallbacktable.cpp
  networkremote/streaming/streamitemtable.cpp
  networkremote/streaming/streamplanner.cpp
  networkremote/streaming/streamresponder.cpp
  networkremote/sync/mediasync.cpp
  networkremote/sync/serverid.cpp
  networkremote/sync/syncconverter.cpp
  networkremote/sync/syncresolver.cpp
  networkremote/sync/syncsong.cpp
  networkremote/sync/syncsourceid.cpp
  networkremote/sync/synceditqueue.cpp
  networkremote/sync/syncstatestore.cpp
  networkremote/zeroconf.cpp

  playlist/dbplaylistitem.cpp
  playlist/dynamicplaylistcontrols.cpp
  playlist/playlist.cpp
  playlist/playlistbackend.cpp
  playlist/playlistcontainer.cpp
  playlist/playlistdelegates.cpp
  playlist/playlistfilterparser.cpp
  playlist/playlistfilter.cpp
  playlist/playlistheader.cpp
  playlist/playlistitem.cpp
  playlist/playlistlistcontainer.cpp
  playlist/playlistlistmodel.cpp
  playlist/playlistlistview.cpp
  playlist/playlistmanager.cpp
  playlist/playlistsaveoptionsdialog.cpp
  playlist/playlistsequence.cpp
  playlist/playlisttabbar.cpp
  playlist/playlistundocommands.cpp
  playlist/playlistview.cpp
  playlist/queue.cpp
  playlist/queuemanager.cpp
  playlist/songloaderinserter.cpp
  playlist/songplaylistitem.cpp

  playlistparsers/asxparser.cpp
  playlistparsers/asxiniparser.cpp
  playlistparsers/cueparser.cpp
  playlistparsers/m3uparser.cpp
  playlistparsers/parserbase.cpp
  playlistparsers/playlistparser.cpp
  playlistparsers/plsparser.cpp
  playlistparsers/wplparser.cpp
  playlistparsers/xmlparser.cpp
  playlistparsers/xspfparser.cpp

  internet/podcasts/addpodcastbyurl.cpp
  internet/podcasts/addpodcastdialog.cpp
  internet/podcasts/addpodcastpage.cpp
  internet/podcasts/episodeinfowidget.cpp
  internet/podcasts/fixedopmlpage.cpp
  internet/podcasts/gpoddersearchpage.cpp
  internet/podcasts/gpoddersync.cpp
  internet/podcasts/gpoddertoptagsmodel.cpp
  internet/podcasts/gpoddertoptagspage.cpp
  internet/podcasts/itunessearchpage.cpp
  internet/podcasts/podcast.cpp
  internet/podcasts/podcastbackend.cpp
  internet/podcasts/podcastdiscoverymodel.cpp
  internet/podcasts/podcastdeleter.cpp
  internet/podcasts/podcastdownloader.cpp
  internet/podcasts/podcastepisode.cpp
  internet/podcasts/podcastinfodialog.cpp
  internet/podcasts/podcastinfowidget.cpp
  internet/podcasts/podcastservice.cpp
  internet/podcasts/podcastservicemodel.cpp
  internet/podcasts/podcastsettingspage.cpp
  internet/podcasts/podcastparser.cpp
  internet/podcasts/podcastupdater.cpp
  internet/podcasts/podcasturlloader.cpp

  smartplaylists/generator.cpp
  smartplaylists/generatorinserter.cpp
  smartplaylists/querygenerator.cpp
  smartplaylists/querywizardplugin.cpp
  smartplaylists/search.cpp
  smartplaylists/searchpreview.cpp
  smartplaylists/searchterm.cpp
  smartplaylists/searchtermwidget.cpp
  smartplaylists/wizard.cpp
  smartplaylists/wizardplugin.cpp

  songinfo/artistbiography.cpp
  songinfo/artistimages.cpp
  songinfo/artistinfoview.cpp
  songinfo/collapsibleinfoheader.cpp
  songinfo/collapsibleinfopane.cpp
  songinfo/karaokepainter.cpp
  songinfo/karaokeview.cpp
  songinfo/lrcparser.cpp
  songinfo/lyricsfetcher.cpp
  songinfo/lyricsinfoprovider.cpp
  songinfo/songinfobase.cpp
  songinfo/songinfofetcher.cpp
  songinfo/songinfoprovider.cpp
  songinfo/songinfosettingspage.cpp
  songinfo/songinfotextview.cpp
  songinfo/songinfoview.cpp
  songinfo/songplaystats.cpp
  songinfo/streamdiscoverer.cpp
  songinfo/syncedlyricsview.cpp

  transcoder/transcodedialog.cpp
  transcoder/transcoder.cpp
  transcoder/transcoderoptionsaac.cpp
  transcoder/transcoderoptionsavaac.cpp
  transcoder/transcoderoptionsdialog.cpp
  transcoder/transcoderoptionserror.cpp
  transcoder/transcoderoptionsfdkaac.cpp
  transcoder/transcoderoptionsflac.cpp
  transcoder/transcoderoptionsmp3.cpp
  transcoder/transcoderoptionsopus.cpp
  transcoder/transcoderoptionsspeex.cpp
  transcoder/transcoderoptionsvoaac.cpp
  transcoder/transcoderoptionsvorbis.cpp
  transcoder/transcoderoptionswma.cpp
  transcoder/transcodersettingspage.cpp

  ui/about.cpp
  ui/addstreamdialog.cpp
  ui/albumcoverchoicecontroller.cpp
  ui/albumcoverexport.cpp
  ui/albumcovermanager.cpp
  ui/albumcovermanagerlist.cpp
  ui/albumcoversearcher.cpp
  ui/appearancesettingspage.cpp
  ui/backgroundstreamssettingspage.cpp
  ui/behavioursettingspage.cpp
  ui/console.cpp
  ui/coverfromurldialog.cpp
  ui/edittagdialog.cpp
  ui/lovedialog.cpp
  ui/equalizer.cpp
  ui/filechooserwidget.cpp
  ui/flowlayout.cpp
  ui/globalshortcutgrabber.cpp
  ui/globalshortcutssettingspage.cpp
  ui/iconloader.cpp
  ui/mainwindow.cpp
  ui/networkproxysettingspage.cpp
  ui/networkremotesettingspage.cpp
  ui/notificationssettingspage.cpp
  ui/organisedialog.cpp
  ui/organiseerrordialog.cpp
  ui/playbacksettingspage.cpp
  ui/qtsystemtrayicon.cpp
  ui/screenshottaker.cpp
  ui/settingscategory.cpp
  ui/settingsdialog.cpp
  ui/settingspage.cpp
  ui/splash.cpp
  ui/songmetadatasettingspage.cpp
  ui/standarditemiconloader.cpp
  ui/symbolicicon.cpp
  ui/streamdetailsdialog.cpp
  ui/systemtrayicon.cpp
  ui/trackselectiondialog.cpp
  ui/windows7thumbbar.cpp

  upnp/sonostopology.cpp
  upnp/upnpdevice.cpp
  upnp/upnpdiscovery.cpp
  upnp/upnpengine.cpp
  upnp/upnpmediaplayer.cpp
  upnp/upnpsoap.cpp
  upnp/upnpsubscription.cpp

  widgets/autoexpandingtreeview.cpp
  widgets/busyindicator.cpp
  widgets/clickablelabel.cpp
  widgets/didyoumean.cpp
  widgets/elidedlabel.cpp
  widgets/equalizerslider.cpp
  widgets/errordialog.cpp
  widgets/fancytabwidget.cpp
  widgets/favoritewidget.cpp
  widgets/filenameformatwidget.cpp
  widgets/fileview.cpp
  widgets/fileviewlist.cpp
  widgets/forcescrollperpixel.cpp
  widgets/freespacebar.cpp
  widgets/fullscreenhypnotoad.cpp
  widgets/groupediconview.cpp
  widgets/lineedit.cpp
  widgets/linetextedit.cpp
  widgets/loginstatewidget.cpp
  widgets/multiloadingindicator.cpp
  widgets/nowplayingwidget.cpp
  widgets/osd.cpp
  widgets/outputbutton.cpp
  widgets/osdpretty.cpp
  widgets/prettyimage.cpp
  widgets/prettyimageview.cpp
  widgets/progressitemdelegate.cpp
  widgets/ratingwidget.cpp
  widgets/renametablineedit.cpp
  widgets/sliderwidget.cpp
  widgets/stickyslider.cpp
  widgets/stretchheaderview.cpp
  widgets/stylehelper.cpp
  widgets/trackslider.cpp
  widgets/tracksliderpopup.cpp
  widgets/tracksliderslider.cpp
  widgets/widgetfadehelper.cpp
)

set(HEADERS
  airplay/airplaydiscovery.h
  airplay/airplayengine.h
  airplay/airplayrtspconnection.h
  airplay/airplaysession.h
  airplay/airplaystream.h

  analyzers/analyzerbase.h
  analyzers/analyzercontainer.h
  analyzers/baranalyzer.h
  analyzers/blockanalyzer.h
  analyzers/boomanalyzer.h
  analyzers/rainbowanalyzer.h
  analyzers/sonogram.h
  analyzers/turbine.h
  analyzers/glanalyzer.h
  analyzers/glanalyzer2.h
  analyzers/glanalyzer3.h
  analyzers/glbase.h

  chromecast/castchannel.h
  chromecast/castdiscovery.h
  chromecast/castmediaplayer.h
  chromecast/chromecastengine.h

  core/appearance.h
  core/application.h
  core/backgroundstreams.h
  core/crashreporting.h
  core/database.h
  core/deletefiles.h
  core/filesystemwatcherinterface.h
  core/globalshortcuts.h
  core/globalshortcutbackend.h
  core/gnomeglobalshortcutbackend.h
  core/kglobalaccelglobalshortcutbackend.h
  core/mergedproxymodel.h
  core/mimedata.h
  core/network.h
  core/organise.h
  core/player.h
  core/qtfslistener.h
  core/sleepinhibitor.h
  core/songloader.h
  core/tagreaderclient.h
  core/taskmanager.h
  core/urlhandler.h

  covers/albumcoverexporter.h
  covers/albumcoverfetcher.h
  covers/albumcoverfetchersearch.h
  covers/albumcoverloader.h
  covers/discogscoverprovider.h
  covers/coverexportrunnable.h
  covers/coverprovider.h
  covers/coverproviders.h
  covers/coversearchstatisticsdialog.h
  covers/currentartloader.h
  covers/kittenloader.h
  covers/musicbrainzcoverprovider.h

  devices/connecteddevice.h
  devices/devicedatabasebackend.h
  devices/devicelister.h
  devices/devicemanager.h
  devices/deviceproperties.h
  devices/devicestatefiltermodel.h
  devices/deviceview.h
  devices/deviceviewcontainer.h
  devices/remotesongsmodel.h
  devices/syncedmusicdialog.h
  devices/synctodevicemenu.h
  devices/filesystemdevice.h
  devices/remotedevicelister.h
  devices/deviceinfo.h

  engines/enginebase.h
  engines/enginerouter.h
  engines/gstengine.h
  engines/gstenginedebug.h
  engines/gstenginepipeline.h
  engines/gstelementdeleter.h
  engines/gstpipelinebase.h
  engines/pipelineview.h

  globalsearch/globalsearch.h
  globalsearch/globalsearchmodel.h
  globalsearch/globalsearchsettingspage.h
  globalsearch/globalsearchview.h
  globalsearch/searchprovider.h
  globalsearch/simplesearchprovider.h
  globalsearch/suggestionwidget.h
  globalsearch/radiobrowsersearchprovider.h

  internet/core/cloudfileservice.h
  internet/digitally/digitallyimportedclient.h
  internet/digitally/digitallyimportedservicebase.h
  internet/digitally/digitallyimportedsettingspage.h
  internet/icecast/icecastbackend.h
  internet/icecast/icecastfilterwidget.h
  internet/icecast/icecastmodel.h
  internet/icecast/icecastservice.h
  internet/core/internetmimedata.h
  internet/core/internetmodel.h
  internet/core/internetservice.h
  internet/core/internetshowsettingspage.h
  internet/core/internetsongmimedata.h
  internet/core/internetview.h
  internet/core/internetviewcontainer.h
  internet/jamendo/jamendoservice.h
  internet/jamendo/jamendourlhandler.h
  internet/core/localredirectserver.h
  internet/magnatune/magnatunedownloaddialog.h
  internet/magnatune/magnatuneservice.h
  internet/magnatune/magnatunesettingspage.h
  internet/core/oauthenticator.h
  internet/internetradio/savedradio.h
  internet/core/scrobbler.h
  internet/somafm/somafmservice.h
  internet/somafm/somafmurlhandler.h
  internet/intergalacticfm/intergalacticfmservice.h
  internet/intergalacticfm/intergalacticfmurlhandler.h
  internet/plex/plexauthenticator.h
  internet/plex/plexlibraryscanner.h
  internet/plex/plexnotificationlistener.h
  internet/plex/plexplaybackreporter.h
  internet/plex/plexservice.h
  internet/plex/plexsettingspage.h
  internet/plex/plexurlhandler.h
  internet/radiobrowser/radiobrowserservice.h
  internet/radiobrowser/radiobrowsersettingspage.h
  internet/radiobrowser/radiobrowserurlhandler.h
  internet/subsonic/subsonicservice.h
  internet/subsonic/subsonicsettingspage.h
  internet/subsonic/subsonicurlhandler.h
  internet/subsonic/subsonicdynamicplaylist.h

  library/groupbydialog.h
  library/library.h
  library/librarybackend.h
  library/librarydirectorymodel.h
  library/libraryfilterwidget.h
  library/librarymodel.h
  library/librarysettingspage.h
  library/libraryview.h
  library/libraryviewcontainer.h
  library/librarywatcher.h
  library/savedgroupingmanager.h

  musicbrainz/acoustidclient.h
  musicbrainz/musicbrainzclient.h
  musicbrainz/tagfetcher.h

  networkremote/networkremotehelper.h
  networkremote/networkremote.h
  networkremote/incomingdataparser.h
  networkremote/internetbrowser.h
  networkremote/outgoingdatacreator.h
  networkremote/pairing/remotetls.h
  networkremote/push/pushsender.h
  networkremote/remoteartistimages.h
  networkremote/remoteclient.h
  networkremote/remotecovers.h
  networkremote/remotesmartplaylists.h
  networkremote/songsender.h
  networkremote/streaming/convertresponder.h
  networkremote/streaming/directresponder.h
  networkremote/streaming/relayresponder.h
  networkremote/streaming/mediahttpserver.h
  networkremote/streaming/pipelineresponder.h
  networkremote/streaming/remoteengine.h
  networkremote/streaming/rendererregistry.h
  networkremote/streaming/streamresponder.h
  networkremote/sync/mediasync.h
  networkremote/sync/syncconverter.h

  playlist/dbplaylistitem.h
  playlist/dynamicplaylistcontrols.h
  playlist/playlist.h
  playlist/playlistbackend.h
  playlist/playlistcontainer.h
  playlist/playlistdelegates.h
  playlist/playlistfilter.h
  playlist/playlistheader.h
  playlist/playlistitem.h
  playlist/playlistitemmimedata.h
  playlist/playlistlistcontainer.h
  playlist/playlistlistmodel.h
  playlist/playlistlistview.h
  playlist/playlistmanager.h
  playlist/playlistsaveoptionsdialog.h
  playlist/playlistsequence.h
  playlist/playlisttabbar.h
  playlist/playlistview.h
  playlist/queue.h
  playlist/queuemanager.h
  playlist/songloaderinserter.h
  playlist/songmimedata.h

  playlistparsers/asxparser.h
  playlistparsers/asxiniparser.h
  playlistparsers/cueparser.h
  playlistparsers/m3uparser.h
  playlistparsers/parserbase.h
  playlistparsers/playlistparser.h
  playlistparsers/plsparser.h
  playlistparsers/xspfparser.h

  internet/podcasts/addpodcastbyurl.h
  internet/podcasts/addpodcastdialog.h
  internet/podcasts/addpodcastpage.h
  internet/podcasts/episodeinfowidget.h
  internet/podcasts/fixedopmlpage.h
  internet/podcasts/gpoddersearchpage.h
  internet/podcasts/gpoddersync.h
  internet/podcasts/gpoddertoptagsmodel.h
  internet/podcasts/gpoddertoptagspage.h
  internet/podcasts/itunessearchpage.h
  internet/podcasts/podcastbackend.h
  internet/podcasts/podcastdiscoverymodel.h
  internet/podcasts/podcastdeleter.h
  internet/podcasts/podcastdownloader.h
  internet/podcasts/podcastinfodialog.h
  internet/podcasts/podcastinfowidget.h
  internet/podcasts/podcastservice.h
  internet/podcasts/podcastservicemodel.h
  internet/podcasts/podcastsettingspage.h
  internet/podcasts/podcastupdater.h
  internet/podcasts/podcasturlloader.h

  smartplaylists/generator.h
  smartplaylists/generatorinserter.h
  smartplaylists/generatormimedata.h
  smartplaylists/querywizardplugin.h
  smartplaylists/searchpreview.h
  smartplaylists/searchtermwidget.h
  smartplaylists/wizard.h
  smartplaylists/wizardplugin.h

  songinfo/artistbiography.h
  songinfo/artistimages.h
  songinfo/artistinfoview.h
  songinfo/collapsibleinfoheader.h
  songinfo/collapsibleinfopane.h
  songinfo/karaokeview.h
  songinfo/lyricsfetcher.h
  songinfo/lyricsinfoprovider.h
  songinfo/songinfobase.h
  songinfo/songinfofetcher.h
  songinfo/songinfoprovider.h
  songinfo/songinfosettingspage.h
  songinfo/songinfotextview.h
  songinfo/songinfoview.h
  songinfo/songplaystats.h
  songinfo/streamdiscoverer.h
  songinfo/syncedlyricsview.h

  transcoder/transcodedialog.h
  transcoder/transcoder.h
  transcoder/transcoderoptionsavaac.h
  transcoder/transcoderoptionsdialog.h
  transcoder/transcoderoptionsmp3.h
  transcoder/transcoderoptionsfdkaac.h
  transcoder/transcoderoptionsflac.h
  transcoder/transcodersettingspage.h

  ui/about.h
  ui/addstreamdialog.h
  ui/albumcoverchoicecontroller.h
  ui/albumcoverexport.h
  ui/albumcovermanager.h
  ui/albumcovermanagerlist.h
  ui/albumcoversearcher.h
  ui/appearancesettingspage.h
  ui/backgroundstreamssettingspage.h
  ui/behavioursettingspage.h
  ui/console.h
  ui/coverfromurldialog.h
  ui/edittagdialog.h
  ui/filechooserwidget.h
  ui/lovedialog.h
  ui/equalizer.h
  ui/globalshortcutgrabber.h
  ui/globalshortcutssettingspage.h
  ui/mainwindow.h
  ui/networkproxysettingspage.h
  ui/networkremotesettingspage.h
  ui/notificationssettingspage.h
  ui/organisedialog.h
  ui/organiseerrordialog.h
  ui/playbacksettingspage.h
  ui/qtsystemtrayicon.h
  ui/screenshottaker.h
  ui/settingscategory.h
  ui/settingsdialog.h
  ui/settingspage.h
  ui/songmetadatasettingspage.h
  ui/standarditemiconloader.h
  ui/streamdetailsdialog.h
  ui/systemtrayicon.h
  ui/trackselectiondialog.h
  ui/windows7thumbbar.h

  upnp/upnpdiscovery.h
  upnp/upnpengine.h
  upnp/upnpmediaplayer.h
  upnp/upnpsubscription.h

  widgets/autoexpandingtreeview.h
  widgets/busyindicator.h
  widgets/clickablelabel.h
  widgets/didyoumean.h
  widgets/elidedlabel.h
  widgets/equalizerslider.h
  widgets/errordialog.h
  widgets/fancytabwidget.h
  widgets/favoritewidget.h
  widgets/filenameformatwidget.h
  widgets/fileview.h
  widgets/fileviewlist.h
  widgets/freespacebar.h
  widgets/groupediconview.h
  widgets/lineedit.h
  widgets/linetextedit.h
  widgets/loginstatewidget.h
  widgets/multiloadingindicator.h
  widgets/nowplayingwidget.h
  widgets/osd.h
  widgets/outputbutton.h
  widgets/osdpretty.h
  widgets/prettyimage.h
  widgets/prettyimageview.h
  widgets/progressitemdelegate.h
  widgets/ratingwidget.h
  widgets/renametablineedit.h
  widgets/sliderwidget.h
  widgets/stickyslider.h
  widgets/stretchheaderview.h
  widgets/trackslider.h
  widgets/tracksliderpopup.h
  widgets/tracksliderslider.h
  widgets/widgetfadehelper.h
)

set(UI
  covers/coversearchstatisticsdialog.ui

  devices/deviceproperties.ui
  devices/deviceviewcontainer.ui

  engines/gstenginedebug.ui

  globalsearch/globalsearchsettingspage.ui
  globalsearch/globalsearchview.ui
  globalsearch/searchproviderstatuswidget.ui
  globalsearch/suggestionwidget.ui

  internet/digitally/digitallyimportedsettingspage.ui
  internet/icecast/icecastfilterwidget.ui
  internet/core/internetshowsettingspage.ui
  internet/core/internetviewcontainer.ui
  internet/magnatune/magnatunedownloaddialog.ui
  internet/magnatune/magnatunesettingspage.ui
  internet/plex/plexsettingspage.ui
  internet/subsonic/subsonicsettingspage.ui
  internet/radiobrowser/radiobrowsersettingspage.ui

  library/groupbydialog.ui
  library/libraryfilterwidget.ui
  library/librarysettingspage.ui
  library/libraryviewcontainer.ui
  library/savedgroupingmanager.ui

  playlist/dynamicplaylistcontrols.ui
  playlist/playlistcontainer.ui
  playlist/playlistsaveoptionsdialog.ui
  playlist/playlistlistcontainer.ui
  playlist/playlistsequence.ui
  playlist/queuemanager.ui

  internet/podcasts/addpodcastbyurl.ui
  internet/podcasts/addpodcastdialog.ui
  internet/podcasts/episodeinfowidget.ui
  internet/podcasts/gpoddersearchpage.ui
  internet/podcasts/itunessearchpage.ui
  internet/podcasts/podcastinfodialog.ui
  internet/podcasts/podcastinfowidget.ui
  internet/podcasts/podcastsettingspage.ui

  smartplaylists/querysearchpage.ui
  smartplaylists/querysortpage.ui
  smartplaylists/searchpreview.ui
  smartplaylists/searchtermwidget.ui
  smartplaylists/wizardfinishpage.ui

  songinfo/songinfosettingspage.ui

  transcoder/transcodedialog.ui
  transcoder/transcodelogdialog.ui
  transcoder/transcoderoptionsaac.ui
  transcoder/transcoderoptionsavaac.ui
  transcoder/transcoderoptionsdialog.ui
  transcoder/transcoderoptionserror.ui
  transcoder/transcoderoptionsfdkaac.ui
  transcoder/transcoderoptionsflac.ui
  transcoder/transcoderoptionsmp3.ui
  transcoder/transcoderoptionsopus.ui
  transcoder/transcoderoptionsspeex.ui
  transcoder/transcoderoptionsvoaac.ui
  transcoder/transcoderoptionsvorbis.ui
  transcoder/transcoderoptionswma.ui
  transcoder/transcodersettingspage.ui

  ui/about.ui
  ui/addstreamdialog.ui
  ui/albumcoverexport.ui
  ui/albumcovermanager.ui
  ui/albumcoversearcher.ui
  ui/appearancesettingspage.ui
  ui/backgroundstreamssettingspage.ui
  ui/behavioursettingspage.ui
  ui/console.ui
  ui/coverfromurldialog.ui
  ui/edittagdialog.ui
  ui/lovedialog.ui
  ui/equalizer.ui
  ui/globalshortcutgrabber.ui
  ui/globalshortcutssettingspage.ui
  ui/mainwindow.ui
  ui/networkproxysettingspage.ui
  ui/networkremotesettingspage.ui
  ui/notificationssettingspage.ui
  ui/organisedialog.ui
  ui/organiseerrordialog.ui
  ui/playbacksettingspage.ui
  ui/settingsdialog.ui
  ui/songmetadatasettingspage.ui
  ui/streamdetailsdialog.ui
  ui/trackselectiondialog.ui

  widgets/equalizerslider.ui
  widgets/errordialog.ui
  widgets/filenameformatwidget.ui
  widgets/fileview.ui
  widgets/loginstatewidget.ui
  widgets/osdpretty.ui
  widgets/trackslider.ui

  wiimotedev/wiimotesettingspage.ui
  wiimotedev/wiimoteshortcutgrabber.ui
)

set(RESOURCES
  ../data/data.qrc
)

set(OTHER_SOURCES)

if (HAVE_TRANSLATIONS)
  set(LINGUAS "All" CACHE STRING "A space-seperated list of translations to compile in to Clementine, or \"None\".")
  if (LINGUAS STREQUAL "All")
    # build LANGUAGES from all existing .po files
    file(GLOB pofiles translations/*.po)
    foreach(pofile ${pofiles})
      get_filename_component(lang ${pofile} NAME_WE)
      list(APPEND LANGUAGES ${lang})
    endforeach(pofile)
  else (LINGUAS STREQUAL "All")
    if (NOT LINGUAS OR LINGUAS STREQUAL "None")
      set (LANGUAGES "")
    else (NOT LINGUAS OR LINGUAS STREQUAL "None")
      string(REGEX MATCHALL [a-zA-Z_@]+
           LANGUAGES ${LINGUAS})
    endif (NOT LINGUAS OR LINGUAS STREQUAL "None")
  endif (LINGUAS STREQUAL "All")
endif(HAVE_TRANSLATIONS)

option(USE_INSTALL_PREFIX "Look for data in CMAKE_INSTALL_PREFIX" ON)

# Visualisations
optional_source(HAVE_VISUALISATIONS
  SOURCES
    visualisations/projectmpresetbundle.cpp
    visualisations/projectmpresetmodel.cpp
    visualisations/projectmvisualisation.cpp
    visualisations/visualisationcontainer.cpp
    visualisations/visualisationoverlay.cpp
    visualisations/visualisationselector.cpp
  HEADERS
    visualisations/projectmpresetmodel.h
    visualisations/projectmvisualisation.h
    visualisations/visualisationcontainer.h
    visualisations/visualisationoverlay.h
    visualisations/visualisationselector.h
  UI
    visualisations/visualisationoverlay.ui
    visualisations/visualisationselector.ui
)

# Lastfm - talks directly to the Last.fm web service API over
# QNetworkAccessManager; no external library dependency, so unlike the other
# optional_source blocks here, this one is unconditional.
list(APPEND SOURCES
  covers/lastfmcoverprovider.cpp
  internet/lastfm/lastfmscrobblecache.cpp
  internet/lastfm/lastfmservice.cpp
  internet/lastfm/lastfmsettingspage.cpp
  internet/lastfm/lastfmws.cpp
  internet/lastfm/lastfmxmlquery.cpp
  internet/listenbrainz/listenbrainzscrobblecache.cpp
  internet/listenbrainz/listenbrainzservice.cpp
  internet/listenbrainz/listenbrainzsettingspage.cpp
  songinfo/lastfmtrackinfoprovider.cpp
  songinfo/tagwidget.cpp
)
list(APPEND HEADERS
  covers/lastfmcoverprovider.h
  internet/lastfm/lastfmservice.h
  internet/lastfm/lastfmsettingspage.h
  internet/listenbrainz/listenbrainzservice.h
  internet/listenbrainz/listenbrainzsettingspage.h
  songinfo/lastfmtrackinfoprovider.h
  songinfo/tagwidget.h
)
list(APPEND UI
  internet/lastfm/lastfmsettingspage.ui
  internet/listenbrainz/listenbrainzsettingspage.ui
)

# Platform specific - OS X
optional_source(APPLE
  SOURCES
    airplay/bonjourairplaydiscovery.cpp
    chromecast/bonjourcastdiscovery.cpp
    core/macfslistener.mm
    core/macglobalshortcutbackend.mm
    core/macmediacontrols.mm
    core/macsleepinhibitor.cpp
    core/mac_startup.mm
    engines/osxdefaultoutputwatcher.cpp
    engines/osxdevicefinder.cpp
    networkremote/bonjour.mm
    ui/globalshortcutgrabber.mm
    ui/macsystemtrayicon.mm
    ui/sfsymbolicon.mm
    widgets/osd_mac.mm
  HEADERS
    airplay/bonjourairplaydiscovery.h
    chromecast/bonjourcastdiscovery.h
    core/macfslistener.h
    core/macglobalshortcutbackend.h
    core/macmediacontrols.h
    engines/osxdefaultoutputwatcher.h
    ui/macsystemtrayicon.h
)

if(APPLE)
  optional_source(HAVE_LIBMTP
   SOURCES
      devices/macdevicelister.mm
    HEADERS
      devices/macdevicelister.h
  )
endif()

# Platform specific - Windows
optional_source(WIN32
  SOURCES
    airplay/windowsairplaydiscovery.cpp
    chromecast/windowscastdiscovery.cpp
    core/windowsmediacontrols.cpp
    core/windowssleepinhibitor.cpp
    engines/directsounddevicefinder.cpp
    networkremote/windowsdnssd.cpp
    networkremote/windowsdnssdbrowser.cpp
    widgets/osd_win.cpp
  HEADERS
    airplay/windowsairplaydiscovery.h
    chromecast/windowscastdiscovery.h
    core/windowsmediacontrols.h
    networkremote/windowsdnssdbrowser.h
)

# Platform specific - X11
optional_source(HAVE_X11 SOURCES widgets/osd_x11.cpp)

# DBUS and MPRIS - Unix specific
if(UNIX AND HAVE_DBUS)
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/dbus)

  # MPRIS 2.0 DBUS interfaces
  qt6_add_dbus_adaptor(SOURCES
      dbus/org.mpris.MediaPlayer2.Player.xml
      core/mpris2.h mpris::Mpris2 core/mpris2_player Mpris2Player)
  qt6_add_dbus_adaptor(SOURCES
      dbus/org.mpris.MediaPlayer2.xml
      core/mpris2.h mpris::Mpris2 core/mpris2_root Mpris2Root)
  qt6_add_dbus_adaptor(SOURCES
      dbus/org.mpris.MediaPlayer2.TrackList.xml
      core/mpris2.h mpris::Mpris2 core/mpris2_tracklist Mpris2TrackList)

  # MPRIS 2.1 DBUS interfaces
  qt6_add_dbus_adaptor(SOURCES
      dbus/org.mpris.MediaPlayer2.Playlists.xml
      core/mpris2.h mpris::Mpris2 core/mpris2_playlists Mpris2Playlists)

  # org.freedesktop.Notifications DBUS interface
  qt6_add_dbus_interface(SOURCES
      dbus/org.freedesktop.Notifications.xml
      dbus/notification)

  # org.gnome.SettingsDaemon interface
  qt6_add_dbus_interface(SOURCES
      dbus/org.gnome.SettingsDaemon.MediaKeys.xml
      dbus/gnomesettingsdaemon)

  # org.kde.KGlobalAccel interfaces
  # these are taken from the KGlobalAccel sources (LGPL 2.1)
  qt6_add_dbus_interface(SOURCES
          dbus/org.kde.KGlobalAccel.xml
          dbus/kglobalaccel)
  qt6_add_dbus_interface(SOURCES
          dbus/org.kde.kglobalaccel.Component.xml
          dbus/kglobalaccelcomponent)

  # org.freedesktop.Avahi.Server interface
  add_custom_command(
      OUTPUT
      ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahiserver.cpp
      ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahiserver.h
      COMMAND ${QT_DBUSXML2CPP_EXECUTABLE}
      dbus/org.freedesktop.Avahi.Server.xml
      -p ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahiserver
      -i dbus/metatypes.h
      DEPENDS dbus/org.freedesktop.Avahi.Server.xml
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  list(APPEND HEADERS ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahiserver.h)
  list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahiserver.cpp)

  # org.freedesktop.Avahi.EntryGroup interface
  add_custom_command(
      OUTPUT
      ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahientrygroup.cpp
      ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahientrygroup.h
      COMMAND ${QT_DBUSXML2CPP_EXECUTABLE}
      dbus/org.freedesktop.Avahi.EntryGroup.xml
      -p ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahientrygroup
      -i dbus/metatypes.h
      DEPENDS dbus/org.freedesktop.Avahi.EntryGroup.xml
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  list(APPEND HEADERS ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahientrygroup.h)
  list(APPEND SOURCES ${CMAKE_CURRENT_BINARY_DIR}/dbus/avahientrygroup.cpp)

  if(HAVE_UDISKS2)
      set_source_files_properties(dbus/org.freedesktop.DBus.ObjectManager.xml
          PROPERTIES NO_NAMESPACE dbus/objectmanager INCLUDE dbus/metatypes.h)
      set_source_files_properties(dbus/org.freedesktop.UDisks2.Filesystem.xml
          PROPERTIES NO_NAMESPACE dbus/udisks2filesystem INCLUDE dbus/metatypes.h)
      set_source_files_properties(dbus/org.freedesktop.UDisks2.Block.xml
          PROPERTIES NO_NAMESPACE dbus/udisks2block INCLUDE dbus/metatypes.h)
      set_source_files_properties(dbus/org.freedesktop.UDisks2.Drive.xml
          PROPERTIES NO_NAMESPACE dbus/udisks2drive INCLUDE dbus/metatypes.h)
      set_source_files_properties(dbus/org.freedesktop.UDisks2.Job.xml
          PROPERTIES NO_NAMESPACE dbus/udisks2job INCLUDE dbus/metatypes.h)
      qt6_add_dbus_interface(SOURCES
          dbus/org.freedesktop.DBus.ObjectManager.xml
          dbus/objectmanager)
      qt6_add_dbus_interface(SOURCES
          dbus/org.freedesktop.UDisks2.Filesystem.xml
          dbus/udisks2filesystem)
      qt6_add_dbus_interface(SOURCES
          dbus/org.freedesktop.UDisks2.Block.xml
          dbus/udisks2block)
      qt6_add_dbus_interface(SOURCES
          dbus/org.freedesktop.UDisks2.Drive.xml
          dbus/udisks2drive)
      qt6_add_dbus_interface(SOURCES
          dbus/org.freedesktop.UDisks2.Job.xml
          dbus/udisks2job)
  endif(HAVE_UDISKS2)

  # Wiimotedev interface classes
  if(ENABLE_WIIMOTEDEV)
    qt6_add_dbus_interface(SOURCES
        dbus/org.wiimotedev.deviceEvents.xml
        dbus/wiimotedev)
  endif(ENABLE_WIIMOTEDEV)
endif(UNIX AND HAVE_DBUS)

optional_source(HAVE_DBUS
  SOURCES
    airplay/avahiairplaydiscovery.cpp
    chromecast/avahicastdiscovery.cpp
    core/dbussleepinhibitor.cpp
    core/mpris.cpp
    core/mpris2.cpp
    core/portalglobalshortcutbackend.cpp
    networkremote/avahi.cpp
  HEADERS
    airplay/avahiairplaydiscovery.h
    chromecast/avahicastdiscovery.h
    core/dbussleepinhibitor.h
    core/mpris.h
    core/mpris2.h
    core/portalglobalshortcutbackend.h
)

optional_source(HAVE_WIIMOTEDEV
  SOURCES
    wiimotedev/shortcuts.cpp
    wiimotedev/wiimotesettingspage.cpp
    wiimotedev/wiimoteshortcutgrabber.cpp
  HEADERS
    wiimotedev/shortcuts.h
    wiimotedev/wiimotesettingspage.h
    wiimotedev/wiimoteshortcutgrabber.h
)

optional_source(HAVE_UDISKS2
  SOURCES devices/udisks2lister.cpp
  HEADERS devices/udisks2lister.h
)

# Libgpod device backend
optional_source(HAVE_LIBGPOD
  INCLUDE_DIRECTORIES ${LIBGPOD_INCLUDE_DIRS}
  SOURCES
    devices/gpoddevice.cpp
    devices/gpodloader.cpp
  HEADERS
    devices/gpoddevice.h
    devices/gpodloader.h
)

# GIO device backend
optional_source(HAVE_GIO
  INCLUDE_DIRECTORIES ${GIO_INCLUDE_DIRS}
  SOURCES devices/giolister.cpp
  HEADERS devices/giolister.h
)

# CDIO backend and device
optional_source(HAVE_AUDIOCD
  SOURCES
    devices/cddadevice.cpp
    devices/cddalister.cpp
    devices/cddasongloader.cpp
    ripper/ripcddialog.cpp
    ripper/ripper.cpp
  HEADERS
    devices/cddadevice.h
    devices/cddalister.h
    devices/cddasongloader.h
    ripper/ripcddialog.h
    ripper/ripper.h
  UI
    ripper/ripcddialog.ui
)

# mtp device
optional_source(HAVE_LIBMTP
  INCLUDE_DIRECTORIES ${LIBMTP_INCLUDE_DIRS}
  SOURCES
    devices/mtpconnection.cpp
    devices/mtpdevice.cpp
    devices/mtploader.cpp
  HEADERS
    devices/mtpdevice.h
    devices/mtploader.h
)

# Moodbar support
optional_source(HAVE_MOODBAR
  SOURCES
    moodbar/moodbarbuilder.cpp
    moodbar/moodbarcontroller.cpp
    moodbar/moodbaritemdelegate.cpp
    moodbar/moodbarloader.cpp
    moodbar/moodbarpipeline.cpp
    moodbar/moodbarproxystyle.cpp
    moodbar/moodbarrenderer.cpp
  HEADERS
    moodbar/moodbarcontroller.h
    moodbar/moodbaritemdelegate.h
    moodbar/moodbarloader.h
    moodbar/moodbarpipeline.h
    moodbar/moodbarproxystyle.h
)

# Google Drive support
optional_source(HAVE_GOOGLE_DRIVE
  SOURCES
    internet/googledrive/googledriveclient.cpp
    internet/googledrive/googledriveservice.cpp
    internet/googledrive/googledrivesettingspage.cpp
    internet/googledrive/googledriveurlhandler.cpp
  HEADERS
    internet/googledrive/googledriveclient.h
    internet/googledrive/googledriveservice.h
    internet/googledrive/googledrivesettingspage.h
    internet/googledrive/googledriveurlhandler.h
  UI
    internet/googledrive/googledrivesettingspage.ui
)

# Dropbox support
optional_source(HAVE_DROPBOX
  SOURCES
    internet/dropbox/dropboxservice.cpp
    internet/dropbox/dropboxsettingspage.cpp
    internet/dropbox/dropboxurlhandler.cpp
  HEADERS
    internet/dropbox/dropboxservice.h
    internet/dropbox/dropboxsettingspage.h
    internet/dropbox/dropboxurlhandler.h
  UI
    internet/dropbox/dropboxsettingspage.ui
)

# Skydrive support
optional_source(HAVE_SKYDRIVE
  SOURCES
    internet/skydrive/skydriveservice.cpp
    internet/skydrive/skydrivesettingspage.cpp
    internet/skydrive/skydriveurlhandler.cpp
  HEADERS
    internet/skydrive/skydriveservice.h
    internet/skydrive/skydrivesettingspage.h
    internet/skydrive/skydriveurlhandler.h
  UI
    internet/skydrive/skydrivesettingspage.ui
)

# Box support
optional_source(HAVE_BOX
  SOURCES
    internet/box/boxservice.cpp
    internet/box/boxsettingspage.cpp
    internet/box/boxurlhandler.cpp
  HEADERS
    internet/box/boxservice.h
    internet/box/boxsettingspage.h
    internet/box/boxurlhandler.h
  UI
    internet/box/boxsettingspage.ui
)

# Seafile support
optional_source(HAVE_SEAFILE
  SOURCES
    internet/seafile/seafileservice.cpp
    internet/seafile/seafilesettingspage.cpp
    internet/seafile/seafileurlhandler.cpp
    internet/seafile/seafiletree.cpp
  HEADERS
    internet/seafile/seafileservice.h
    internet/seafile/seafilesettingspage.h
    internet/seafile/seafileurlhandler.h
    internet/seafile/seafiletree.h
  UI
    internet/seafile/seafilesettingspage.ui
)

# Remote Clementine library source
if (HAVE_REMOTE_CLEMENTINE)
  list(APPEND SOURCES
    internet/remoteclementine/remoteclementineconnection.cpp
    internet/remoteclementine/remoteclementinediscovery.cpp
    internet/remoteclementine/remoteclementineparser.cpp
    internet/remoteclementine/remoteclementineproxy.cpp
    internet/remoteclementine/remoteclementineservice.cpp
    internet/remoteclementine/remoteclementinesettingspage.cpp
    internet/remoteclementine/remoteclementineurlhandler.cpp
    internet/remoteclementine/tlspsksocket.cpp
  )
  list(APPEND HEADERS
    internet/remoteclementine/remoteclementineconnection.h
    internet/remoteclementine/remoteclementinediscovery.h
    internet/remoteclementine/remoteclementineproxy.h
    internet/remoteclementine/remoteclementineservice.h
    internet/remoteclementine/remoteclementinesettingspage.h
    internet/remoteclementine/remoteclementineurlhandler.h
    internet/remoteclementine/tlspsksocket.h
  )
  list(APPEND UI
    internet/remoteclementine/remoteclementinesettingspage.ui
  )
  if (APPLE)
    list(APPEND SOURCES
      internet/remoteclementine/bonjourremoteclementinediscovery.cpp
    )
    list(APPEND HEADERS
      internet/remoteclementine/bonjourremoteclementinediscovery.h
    )
  elseif (WIN32)
    list(APPEND SOURCES
      internet/remoteclementine/windowsremoteclementinediscovery.cpp
    )
    list(APPEND HEADERS
      internet/remoteclementine/windowsremoteclementinediscovery.h
    )
  elseif (HAVE_DBUS)
    list(APPEND SOURCES
      internet/remoteclementine/avahiremoteclementinediscovery.cpp
    )
    list(APPEND HEADERS
      internet/remoteclementine/avahiremoteclementinediscovery.h
    )
  endif()
endif (HAVE_REMOTE_CLEMENTINE)

# Pulse audio integration
optional_source(HAVE_LIBPULSE
  INCLUDE_DIRECTORIES
    ${LIBPULSE_INCLUDE_DIRS}
  SOURCES
    engines/pulsedevicefinder.cpp
)

# ALSA integration
optional_source(HAVE_ALSA
  SOURCES
    engines/alsadevicefinder.cpp
)

# Hack to add Clementine to the Unity system tray whitelist
optional_source(LINUX
  SOURCES core/ubuntuunityhack.cpp
  HEADERS core/ubuntuunityhack.h
)

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/version.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/version.h)

qt6_wrap_cpp(MOC ${HEADERS})
qt6_wrap_ui(UIC ${UI})
qt6_add_resources(QRC ${RESOURCES})

if(HAVE_TRANSLATIONS)
  add_pot(POT
    ${CMAKE_CURRENT_SOURCE_DIR}/translations/header
    ${CMAKE_CURRENT_SOURCE_DIR}/translations/translations.pot
    ${SOURCES} ${MOC} ${UIC} ${OTHER_SOURCES}
    ../data/oauthsuccess.html
  )
  add_po(PO clementine_
    LANGUAGES ${LANGUAGES}
    DIRECTORY translations
  )
endif(HAVE_TRANSLATIONS)

add_library(clementine_lib ${CLEMENTINE_LIB_TYPE}
  ${SOURCES}
  ${MOC}
  ${UIC}
  ${QRC}
  ${POT}
  ${PO}
  ${OTHER_UIC_SOURCES}
)

target_link_libraries(clementine_lib
  cast_channel
  mini-gmp
  monocypher
  OpenSSL::Crypto
  qrcodegen
  libclementine-common
  libclementine-tagreader
  libclementine-remote

  ${TAGLIB_LIBRARIES}
  ${MYGPOQT5_LIBRARIES}
  ${CHROMAPRINT_LIBRARIES}
  ${GOBJECT_LIBRARIES}
  ${GLIB_LIBRARIES}
  ${GIO_LIBRARIES}
  ${QT_LIBRARIES}
  ${GSTREAMER_BASE_LIBRARIES}
  ${GSTREAMER_LIBRARIES}
  ${GSTREAMER_APP_LIBRARIES}
  ${GSTREAMER_TAG_LIBRARIES}
  ${GSTREAMER_PBUTILS_LIBRARIES}
  ${QTSINGLEAPPLICATION_LIBRARIES}
  ${QTSINGLECOREAPPLICATION_LIBRARIES}
  ${CMAKE_THREAD_LIBS_INIT}
  ZLIB::ZLIB
  SQLite::SQLite3

  Qocoa
)

link_directories(
  ${CHROMAPRINT_LIBRARY_DIRS}
  ${GSTREAMER_APP_LIBRARY_DIRS}
  ${GLEW_LIBRARY_DIRS}
)

if(HAVE_VISUALISATIONS)
  target_link_libraries(clementine_lib ${LIBPROJECTM_LIBRARIES})
endif(HAVE_VISUALISATIONS)

if(HAVE_LIBGPOD)
  link_directories(${LIBGPOD_LIBRARY_DIRS})
  target_link_libraries(clementine_lib ${LIBGPOD_LIBRARIES})
endif(HAVE_LIBGPOD)

if(HAVE_GIO)
  target_link_libraries(clementine_lib ${GIO_LIBRARIES})
endif(HAVE_GIO)

if(HAVE_AUDIOCD)
  target_link_libraries(clementine_lib ${CDIO_LIBRARIES})
endif(HAVE_AUDIOCD)

if(HAVE_MOODBAR)
  target_link_libraries(clementine_lib gstmoodbar)
endif()

if(HAVE_LIBMTP)
  link_directories(${LIBMTP_LIBRARY_DIRS})
  target_link_libraries(clementine_lib ${LIBMTP_LIBRARIES})
endif(HAVE_LIBMTP)

if(HAVE_SENTRY)
  target_link_libraries(clementine_lib sentry::sentry)
endif(HAVE_SENTRY)

if(HAVE_LIBPULSE)
  target_link_libraries(clementine_lib ${LIBPULSE_LIBRARIES})
endif()

if(HAVE_ALSA)
  target_link_libraries(clementine_lib ${ALSA_LIBRARIES})
endif(HAVE_ALSA)

if(HAVE_REMOTE_CLEMENTINE)
  target_link_libraries(clementine_lib OpenSSL::SSL)
endif(HAVE_REMOTE_CLEMENTINE)

if (APPLE)
  target_link_libraries(clementine_lib
    "-framework AppKit"
    "-framework Carbon"
    "-framework CoreAudio"
    "-framework DiskArbitration"
    "-framework Foundation"
    "-framework IOKit"
    "-framework MediaPlayer"
    "-framework ScriptingBridge"
    "-framework Security"
    "-framework UserNotifications"
  )
  if (HAVE_SPARKLE)
    include_directories(${SPARKLE}/Headers)
    target_link_libraries(clementine_lib ${SPARKLE})
  endif (HAVE_SPARKLE)
else (APPLE)
  target_link_libraries(clementine_lib ${QXT_LIBRARIES})
endif (APPLE)

if (WIN32)
  target_link_libraries(clementine_lib
    protobuf
    dsound
    dwmapi
    runtimeobject
    shcore
    shlwapi
  )
endif (WIN32)

if (UNIX AND NOT APPLE)
  # Hack: the Gold linker pays attention to the order that libraries are
  # specified on the link line.  -lX11 and -ldl are provided earlier in the link
  # command but they're actually used by libraries that appear after them, so
  # they end up getting ignored.  This appends them to the very end of the link
  # line, ensuring they're always used.
  if (FREEBSD)
    target_link_libraries(clementine_lib ${X11_X11_LIB})
  else ()
    target_link_libraries(clementine_lib ${X11_X11_LIB} ${CMAKE_DL_LIBS})
  endif ()
endif ()

add_dependencies(clementine_lib qtsingleapplication)


###############################################################################

set(EXECUTABLE_OUTPUT_PATH ..)

# Show the console window in debug mode on Windows
if (NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT ENABLE_WIN32_CONSOLE)
  set(CLEMENTINE-WIN32-FLAG WIN32)
endif (NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT ENABLE_WIN32_CONSOLE)

# resource file for windows
if(WIN32)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/../dist/windows/windres.rc.in
                 ${CMAKE_CURRENT_BINARY_DIR}/windres.rc)
  set(CLEMENTINE-WIN32-RESOURCES windres.rc)
endif(WIN32)

add_executable(clementine
  MACOSX_BUNDLE
  ${CLEMENTINE-WIN32-FLAG}
  ${CLEMENTINE-WIN32-RESOURCES}
  main.cpp
)

if (FREEBSD)
  target_link_libraries(clementine execinfo)
endif (FREEBSD)

target_link_libraries(clementine
  clementine_lib
)

# macdeploy.py relies on the blob being built first.
add_dependencies(clementine clementine-tagreader)

set_target_properties(clementine PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "../dist/Info.plist"
)

# projectM presets, fetched by CI, packed into one file next to the exe.
# Optional, so a local build without them still configures; the app falls
# back to projectM's built-in idle preset.
set(PROJECTM_PRESETS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/libprojectm/presets-cream")
set(PROJECTM_PRESETS_RCC "${CMAKE_BINARY_DIR}/projectm-presets.rcc")
if (HAVE_VISUALISATIONS AND (WIN32 OR APPLE) AND EXISTS "${PROJECTM_PRESETS_DIR}")
  include(${CMAKE_SOURCE_DIR}/cmake/ProjectMPresets.cmake)
  add_projectm_presets_rcc(projectm-presets
    "${PROJECTM_PRESETS_DIR}" "${PROJECTM_PRESETS_RCC}")
  set(HAVE_PROJECTM_PRESETS_RCC ON)
endif ()

if (APPLE)
  install(FILES ../dist/clementine.icns
    DESTINATION "${CMAKE_BINARY_DIR}/clementine.app/Contents/Resources")
  install(FILES ../dist/qt.conf
    DESTINATION "${CMAKE_BINARY_DIR}/clementine.app/Contents/Resources")

  if (HAVE_PROJECTM_PRESETS_RCC)
    install(FILES "${PROJECTM_PRESETS_RCC}"
      DESTINATION "${CMAKE_BINARY_DIR}/clementine.app/Contents/Resources")
  endif()

  if (HAVE_SENTRY)
    # sentry-native's Crashpad backend looks for its handler next to the
    # executable. codesign.py signs it along with the rest of the bundle.
    install(PROGRAMS "${SENTRY_CRASHPAD_HANDLER}"
      DESTINATION "${CMAKE_BINARY_DIR}/clementine.app/Contents/MacOS")
  endif (HAVE_SENTRY)

  # macdeploy.py's install_name_tool rewrites invalidate whatever ad-hoc
  # signature Homebrew shipped on each copied dylib/framework. On Apple
  # Silicon the kernel refuses to load any Mach-O with an invalid (not just
  # missing) signature, so the app is unlaunchable until everything is
  # re-signed - even just ad-hoc, with no Developer ID configured. That's
  # why codesign.py always runs here, not only when producing a
  # distributable build.
  if (APPLE_DEVELOPER_ID)
    set(CLEMENTINE_CODESIGN_IDENTITY ${APPLE_DEVELOPER_ID})
  else()
    set(CLEMENTINE_CODESIGN_IDENTITY "-")
  endif()

  if (USE_BUNDLE)
    add_custom_command(TARGET clementine
      POST_BUILD
      COMMAND
      ${CMAKE_CURRENT_SOURCE_DIR}/../dist/macdeploy.py ${PROJECT_BINARY_DIR}/clementine.app -f
      COMMAND
      ${CMAKE_CURRENT_SOURCE_DIR}/../dist/codesign.py ${CLEMENTINE_CODESIGN_IDENTITY} ${PROJECT_BINARY_DIR}/clementine.app ${CMAKE_CURRENT_SOURCE_DIR}/../dist/entitlements.plist
      WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
      # Real Developer ID identities look like "Developer ID Application:
      # Name (TEAMID)" - without VERBATIM, CMake's Makefile generator
      # doesn't reliably shell-escape the parentheses in that string, which
      # breaks the generated `sh -c` command with a syntax error.
      VERBATIM
    )
  endif(USE_BUNDLE)

  # `clementine` is already signed with APPLE_DEVELOPER_ID (or ad-hoc, see
  # above) as part of its own POST_BUILD step. APPLE_NOTARIZE_API_KEY_PATH
  # (path to an App Store Connect API key JSON file, see dist/notarize.py)
  # additionally submits the signed app/dmg to Apple's notary service and
  # staples the ticket - required for the app to run cleanly on other
  # people's Macs.
  # Both cache vars are optional - without them `make dmg` still produces a
  # (locally-runnable, ad-hoc-signed) dmg for other devs without a
  # certificate.

  # `sign` re-seals the app bundle with whatever identity is configured
  # (ad-hoc by default, same as the POST_BUILD step above). It's always
  # defined, not just when APPLE_DEVELOPER_ID is set, because `make install`
  # (which copies clementine.icns/qt.conf into
  # Contents/Resources) adds files to the bundle *after* POST_BUILD already
  # sealed it, invalidating that signature - so packaging needs to re-sign
  # after install, and this target is what does that (and also serves as a
  # manual re-sign-without-rebuild convenience for local dev).
  add_custom_target(
    sign
    COMMAND
    ${PROJECT_SOURCE_DIR}/dist/codesign.py ${CLEMENTINE_CODESIGN_IDENTITY} ${PROJECT_BINARY_DIR}/clementine.app ${PROJECT_SOURCE_DIR}/dist/entitlements.plist
    DEPENDS clementine
    VERBATIM
  )
  set(CLEMENTINE_APP_TARGET sign)

  if (APPLE_DEVELOPER_ID)
    if (APPLE_NOTARIZE_API_KEY_PATH)
      add_custom_target(
        notarize-app
        COMMAND
        ${PROJECT_SOURCE_DIR}/dist/notarize.py ${APPLE_NOTARIZE_API_KEY_PATH} ${PROJECT_BINARY_DIR}/clementine.app
        DEPENDS sign
        VERBATIM
      )
      set(CLEMENTINE_APP_TARGET notarize-app)
    endif()
  endif()

  add_custom_command(
    OUTPUT ${PROJECT_BINARY_DIR}/clementine-${CLEMENTINE_VERSION_SPARKLE}.dmg
    COMMAND ${CMAKE_COMMAND} -E remove -f ${PROJECT_BINARY_DIR}/clementine-${CLEMENTINE_VERSION_SPARKLE}.dmg
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/../dist/create-dmg.sh ${PROJECT_BINARY_DIR}/clementine.app
    COMMAND ${CMAKE_COMMAND} -E rename
      ${PROJECT_BINARY_DIR}/clementine.dmg
      ${PROJECT_BINARY_DIR}/clementine-${CLEMENTINE_VERSION_SPARKLE}.dmg
    DEPENDS ${CLEMENTINE_APP_TARGET}
    WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
  )
  add_custom_target(dmg
    DEPENDS ${PROJECT_BINARY_DIR}/clementine-${CLEMENTINE_VERSION_SPARKLE}.dmg)

  if (APPLE_NOTARIZE_API_KEY_PATH)
    # Deliberately no DEPENDS: `dmg` reaches the app through notarize-app,
    # and a custom target is always out of date, so depending on it here
    # submitted the app to Apple a second time - three round trips per
    # build instead of two. Run `make dmg` first (CI does); the notary
    # service will reject a missing file clearly enough if you don't.
    add_custom_target(
      notarize-dmg
      COMMAND
      ${PROJECT_SOURCE_DIR}/dist/notarize.py ${APPLE_NOTARIZE_API_KEY_PATH} ${PROJECT_BINARY_DIR}/clementine-${CLEMENTINE_VERSION_SPARKLE}.dmg
      VERBATIM
    )
  endif()
else (APPLE)
  install(TARGETS clementine
    RUNTIME DESTINATION bin
  )

  if (HAVE_SENTRY AND CRASHPAD_HANDLER_INSTALL_DIR)
    install(PROGRAMS "${SENTRY_CRASHPAD_HANDLER}"
      DESTINATION "${CRASHPAD_HANDLER_INSTALL_DIR}")
  endif ()
endif (APPLE)
