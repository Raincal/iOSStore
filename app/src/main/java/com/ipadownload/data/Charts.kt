package com.ipadownload.data

import androidx.annotation.StringRes
import com.ipadownload.R

/** App Store chart feeds (itunes.apple.com legacy RSS, all verified to accept a genre filter). */
enum class ChartType(val feed: String, @StringRes val titleRes: Int, val device: Device) {
    TopFree("topfreeapplications", R.string.chart_top_free, Device.iPhone),
    TopPaid("toppaidapplications", R.string.chart_top_paid, Device.iPhone),
    TopGrossing("topgrossingapplications", R.string.chart_top_grossing, Device.iPhone),
    New("newapplications", R.string.chart_new, Device.iPhone),
    NewFree("newfreeapplications", R.string.chart_new_free, Device.iPhone),
    NewPaid("newpaidapplications", R.string.chart_new_paid, Device.iPhone),
    IpadTopFree("topfreeipadapplications", R.string.chart_top_free, Device.iPad),
    IpadTopPaid("toppaidipadapplications", R.string.chart_top_paid, Device.iPad),
    IpadTopGrossing("topgrossingipadapplications", R.string.chart_top_grossing, Device.iPad);

    companion object {
        fun forDevice(device: Device) = entries.filter { it.device == device }
    }
}

/** iPhone / iPad are brand names and the same in every language. */
enum class Device(val label: String, val searchEntity: String) {
    iPhone("iPhone", "software"),
    iPad("iPad", "iPadSoftware"),
}

data class Genre(val id: Int, @StringRes val nameRes: Int, val parent: Int? = null)

/** App Store application genres (MZStoreServices genre tree, id 36). */
object Genres {
    val all = Genre(36, R.string.genre_all)

    val top: List<Genre> = listOf(
        Genre(6014, R.string.genre_6014), Genre(6000, R.string.genre_6000), Genre(6017, R.string.genre_6017), Genre(6016, R.string.genre_6016),
        Genre(6015, R.string.genre_6015), Genre(6023, R.string.genre_6023), Genre(6013, R.string.genre_6013), Genre(6012, R.string.genre_6012),
        Genre(6020, R.string.genre_6020), Genre(6011, R.string.genre_6011), Genre(6010, R.string.genre_6010), Genre(6009, R.string.genre_6009),
        Genre(6008, R.string.genre_6008), Genre(6007, R.string.genre_6007), Genre(6006, R.string.genre_6006), Genre(6024, R.string.genre_6024),
        Genre(6005, R.string.genre_6005), Genre(6004, R.string.genre_6004), Genre(6003, R.string.genre_6003), Genre(6002, R.string.genre_6002),
        Genre(6001, R.string.genre_6001), Genre(6018, R.string.genre_6018), Genre(6021, R.string.genre_6021), Genre(6022, R.string.genre_6022),
        Genre(6025, R.string.genre_6025), Genre(6026, R.string.genre_6026), Genre(6027, R.string.genre_6027),
    )

    val games: List<Genre> = listOf(
        Genre(7001, R.string.genre_7001, 6014), Genre(7002, R.string.genre_7002, 6014), Genre(7003, R.string.genre_7003, 6014),
        Genre(7004, R.string.genre_7004, 6014), Genre(7005, R.string.genre_7005, 6014), Genre(7006, R.string.genre_7006, 6014),
        Genre(7007, R.string.genre_7007, 6014), Genre(7008, R.string.genre_7008, 6014), Genre(7009, R.string.genre_7009, 6014),
        Genre(7011, R.string.genre_7011, 6014), Genre(7012, R.string.genre_7012, 6014), Genre(7013, R.string.genre_7013, 6014),
        Genre(7014, R.string.genre_7014, 6014), Genre(7015, R.string.genre_7015, 6014), Genre(7016, R.string.genre_7016, 6014),
        Genre(7017, R.string.genre_7017, 6014), Genre(7018, R.string.genre_7018, 6014), Genre(7019, R.string.genre_7019, 6014),
    )

    val selectable: List<Genre> = listOf(all) + top + games

    fun byId(id: Int) = selectable.firstOrNull { it.id == id } ?: all
}
